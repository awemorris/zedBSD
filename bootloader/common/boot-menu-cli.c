/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The boot menu's command line, at the prompt "ok".
 *
 * The typed line is read by the small Forth of ok-forth.h, whose commands of
 * the loader change the settings through the same choices and the same lines
 * changed by hand as the screens, so both make the same configuration.  The
 * output is rows of text in ok-screen.h, which the loader draws.  A long
 * answer is made row by row as the screen takes it, so it stops at the end of
 * each page.  One function, ok_go(), carries all of it on until it needs a
 * key, has run for a while or has an action for the loader.
 *
 * A command that needs the disks asks the loader to read them (ZBL_MENU_DISKS)
 * before it does anything, and is run again when they are there; a directory
 * is taken from the loader one name at a time (ZBL_MENU_DIRECTORY).  The
 * names of the disks and the words of their lists are in boot-menu-disks.c.
 */

#include "bootloader/common/boot-menu-internal.h"
#include "bootloader/common/start-screen.h"

/* How far the interpreter goes at a time, and how many times before the keys are looked at. */
#define OK_STEPS 4096U
#define OK_TURNS 64U

/* The prompt, the prompt inside a definition, and the question at the end of a page. */
#define OK_PROMPT "ok "
#define OK_PROMPT_COMPILING "] "
#define OK_MORE "More [<space>,<cr>,q] ?"

/* What stands while the disks are read, and the question under the list they are chosen from. */
#define OK_LOOKING "Looking for disks..."
#define OK_CHOOSE "Enter Selection, q to quit: "

/* What the commands answer. */
#define TEXT_SETENV_USAGE "Usage: setenv NAME VALUE"
#define TEXT_UNSETENV_USAGE "Usage: unsetenv NAME"
#define TEXT_SET_DEFAULT_USAGE "Usage: set-default NAME"
#define TEXT_BOOT_USAGE "Usage: boot [DEVICE] [FILE] [NAME=VALUE ...]"
#define TEXT_CANNOT_TAKE_AWAY " cannot be taken away. Use set-default."
#define TEXT_NO_SAVED "There are no saved settings."
#define TEXT_ALL_SAVED "All settings are the saved ones."
#define TEXT_CHOSEN "The settings before are chosen."
#define TEXT_NO_OTHER "There are no other settings."
#define TEXT_CANNOT_SAVE "The settings cannot be saved from here. What was set holds for this start only."
#define TEXT_NO_FILES "No files match."
#define TEXT_NOT_SET " is not set."
#define TEXT_CANNOT_OPEN_DEVICE "Can't open boot device"
#define TEXT_CANNOT_OPEN_FILE "Can't open boot file"
#define TEXT_BOOT_MORE "DEVICE is a name of partitions, as disk0:3, or disk0:1,IMAGE.  FILE is a kernel: vmunix.old, /boot/vmunix.old or disk0:1,NAME."
#define TEXT_CHOSEN_HEAD " is chosen. Control-Y puts it on the line."
#define TEXT_SETENV_MORE "boot-device, boot-file and data-file choose what is started."
#define TEXT_FORTH_WORD " is a Forth word."
#define TEXT_UNKNOWN_WORD " ?"
#define TEXT_SECONDS_HEAD "zedBSD starts in "
#define TEXT_SECONDS_TAIL " seconds unless a key is pressed."

/* The word of boot for a login on the console, and the line it stands for. */
#define TEXT_BOOT_CONSOLE "console"
#define BOOT_CONSOLE_LINE "login=console"

/* The line above the first prompt after Control-C, and its two halves for a narrow screen. */
#define TEXT_HINT_HEAD "Type \"menu\" for the boot menu,"
#define TEXT_HINT_TAIL "\"help\" for the commands."
#define TEXT_HINT TEXT_HINT_HEAD " " TEXT_HINT_TAIL

/* The commands, in the order of the table below. */
enum ok_command {
	OK_COMMAND_BOOT = 0,
	OK_COMMAND_PRINTENV,
	OK_COMMAND_SETENV,
	OK_COMMAND_UNSETENV,
	OK_COMMAND_SET_DEFAULT,
	OK_COMMAND_SET_DEFAULTS,
	OK_COMMAND_BEFORE,
	OK_COMMAND_SAVE,
	OK_COMMAND_DIR,
	OK_COMMAND_PROBE_SCSI,
	OK_COMMAND_PROBE_SCSI_ALL,
	OK_COMMAND_PARTITIONS,
	OK_COMMAND_SHOW_DISKS,
	OK_COMMAND_DEVALIAS,
	OK_COMMAND_SHOW_DEVS,
	OK_COMMAND_BANNER,
	OK_COMMAND_MENU,
	OK_COMMAND_RESET_ALL,
	OK_COMMAND_POWER_OFF,
	OK_COMMAND_WORDS,
	OK_COMMAND_HELP,
	OK_COMMAND_COUNT
};

/* The commands of the loader, and whether the rest of the line is their own. */
static const struct zbl_ok_command ok_commands[OK_COMMAND_COUNT] = {
	{ "boot", 1 },
	{ "printenv", 1 },
	{ "setenv", 1 },
	{ "unsetenv", 1 },
	{ "set-default", 1 },
	{ "set-defaults", 0 },
	{ "before", 0 },
	{ "save", 0 },
	{ "dir", 1 },
	{ "probe-scsi", 0 },
	{ "probe-scsi-all", 0 },
	{ "partitions", 1 },
	{ "show-disks", 0 },
	{ "devalias", 0 },
	{ "show-devs", 0 },
	{ "banner", 0 },
	{ "menu", 0 },
	{ "reset-all", 0 },
	{ "power-off", 0 },
	{ "words", 0 },
	{ "help", 1 },
};

/* One line of the help and the command it tells of. */
struct ok_help {
	const char *command;
	const char *text;
};

/* The help, in the order it is listed. */
static const struct ok_help ok_help_lines[] = {
	{ "boot", "boot [DEVICE] [FILE] [console] [NAME=VALUE ...]" },
	{ "boot", "                      start zedBSD, with changes for this start only" },
	{ "boot", "                      console: log in on the console" },
	{ "printenv", "printenv [NAME]       show the settings" },
	{ "setenv", "setenv NAME VALUE     change a setting for this start" },
	{ "unsetenv", "unsetenv NAME         take a setting away" },
	{ "set-default", "set-default NAME      take a setting back to the saved one" },
	{ "set-defaults", "set-defaults          take all settings back to the saved ones" },
	{ "before", "before                take the settings saved before" },
	{ "save", "save                  save the settings as the usual ones" },
	{ "probe-scsi", "probe-scsi            look again for the disks, by what they hang on" },
	{ "partitions", "partitions [DISK[:N]] list the partitions" },
	{ "show-disks", "show-disks            list the disks and choose one for Control-Y" },
	{ "devalias", "devalias              list the short names" },
	{ "show-devs", "show-devs             list the device paths" },
	{ "dir", "dir DISK:N[,PATH]     list a directory" },
	{ "dir", "dir [PART]            list the kernels and images" },
	{ "banner", "banner                show the machine and the version" },
	{ "menu", "menu                  go to the menu" },
	{ "reset-all", "reset-all             restart the machine" },
	{ "power-off", "power-off             turn the machine off" },
	{ "words", "words                 list all words" },
	{ "help", "help [NAME]           tell of one command" },
};

/* How many lines the help has. */
#define OK_HELP_COUNT ((unsigned)(sizeof(ok_help_lines) / sizeof(ok_help_lines[0])))

static enum zbl_menu_action ok_go(struct zbl_menu *menu);
static enum zbl_menu_action ok_enter(struct zbl_menu *menu);
static enum zbl_menu_action ok_paused_key(struct zbl_menu *menu, const struct zbl_menu_key *key);
static enum zbl_menu_action ok_prompt_key(struct zbl_menu *menu, const struct zbl_menu_key *key);
static void ok_drop(struct zbl_menu *menu);
static void ok_restore(struct zbl_menu *menu);
static int ok_flush(struct zbl_ok *ok);
static void ok_job_next(struct zbl_menu *menu);
static void ok_job_help(struct zbl_ok *ok);
static void ok_job_words(struct zbl_ok *ok);
static void ok_job_rows(struct zbl_menu *menu);
static void ok_job_list(struct zbl_menu *menu);
static int ok_command_run(struct zbl_menu *menu);
static int command_wants_disks(const struct zbl_menu *menu, unsigned command, struct zbl_ok_text argument);
static void command_list(struct zbl_menu *menu, enum zbl_ok_list list);
static void command_partitions(struct zbl_menu *menu, struct zbl_ok_text argument);
static void command_dir(struct zbl_menu *menu, struct zbl_ok_text argument);
static enum zbl_menu_action ok_choose_key(struct zbl_menu *menu, const struct zbl_menu_key *key);
static int boot_words(struct zbl_ok_text argument, struct zbl_ok_text words[2], unsigned *count);
static void boot_added(struct zbl_ok_text argument, char *added, size_t size);
static void boot_keep(struct zbl_menu *menu);
static int boot_startable(const struct zbl_menu *menu);
static void loader_word(const struct zbl_menu *menu, struct menu_text *text);
static void command_boot(struct zbl_menu *menu, struct zbl_ok_text argument);
static void command_boot_start(struct zbl_menu *menu);
static void command_boot_failed(struct zbl_menu *menu, const char *device, const char *file, const char *args, const char *why, const char *tail);
static void command_printenv(struct zbl_menu *menu, struct zbl_ok_text argument);
static void command_setenv(struct zbl_menu *menu, struct zbl_ok_text argument);
static void command_unsetenv(struct zbl_menu *menu, struct zbl_ok_text argument);
static void command_set_default(struct zbl_menu *menu, struct zbl_ok_text argument);
static void command_set_defaults(struct zbl_menu *menu);
static void command_before(struct zbl_menu *menu);
static void command_save(struct zbl_menu *menu);
static void command_banner(struct zbl_menu *menu);
static void command_job(struct zbl_menu *menu, enum zbl_ok_job job, struct zbl_ok_text part);
static void command_help(struct zbl_menu *menu, struct zbl_ok_text argument);
static void command_end(struct zbl_menu *menu);
static void value_line(struct zbl_menu *menu, struct zbl_ok_text name, int tell_unset);
static void problem_line(struct zbl_menu *menu);
static void out_line(struct zbl_ok *ok, const char *string);
static void out_bytes(struct zbl_ok *ok, const char *bytes, size_t length);
static void out_end(struct zbl_ok *ok);
static void out_front(struct zbl_ok *ok, const char *string);
static int word_next(struct zbl_ok_text line, size_t *position, struct zbl_ok_text *word);
static int word_has_equal(struct zbl_ok_text word);
static int word_is(struct zbl_ok_text word, const char *string);
static void text_copy(char *destination, size_t size, const char *bytes, size_t length);
static void bytes_copy(void *destination, const void *source, size_t size);
static size_t string_length(const char *string);

/*
 * Empties the command line; the screen's size is taken when the loader gives it.
 */
void
menu_cli_init(
	struct zbl_menu *menu)
{
	struct zbl_ok *ok;

	/* Without storage the command line is never opened. */
	ok = menu->machine->ok;
	if (ok == NULL)
		return;

	/* The interpreter, the typed line and a screen that takes writes before its size is given. */
	zbl_ok_forth_init(&ok->forth, ok_commands, OK_COMMAND_COUNT);
	zbl_ok_line_init(&ok->line);
	zbl_ok_screen_init(&ok->screen, ZBL_OK_COLUMNS_MAX, ZBL_OK_ROWS_MAX);
	ok->columns = 0U;
	ok->rows = 0U;
	ok->holding = 0;
	ok->hint = 0;

	/* Nothing is running or waiting. */
	ok->mode = ZBL_OK_MODE_PROMPT;
	ok->job = ZBL_OK_JOB_NONE;
	ok->job_row = 0U;
	ok->job_part[0] = '\0';
	ok->out_length = 0U;
	ok->out_shown = 0U;
	ok->after = ZBL_MENU_NONE;
	ok->kept_edits_length = 0U;

	/* The disks are read when a command first needs them. */
	ok->disks_known = 0;
	ok->disks_fresh = 0;
	ok->probe = 0;
}

/*
 * Takes a key on the command line; every key is the command line's.
 */
int
menu_cli_key(
	struct zbl_menu *menu,
	const struct zbl_menu_key *key,
	enum zbl_menu_action *action)
{
	struct zbl_ok *ok;

	/* What a key does depends on what the command line is doing. */
	ok = menu->machine->ok;
	switch (ok->mode) {
	case ZBL_OK_MODE_BUSY:
		/* Escape stops what runs; any other key is dropped and the run goes on. */
		if (key->kind == ZBL_MENU_KEY_ESCAPE) {
			zbl_ok_forth_stop(&ok->forth);
			ok->job = ZBL_OK_JOB_NONE;
			*action = ok_go(menu);
		} else {
			*action = ZBL_MENU_RUN;
		}

		break;
	case ZBL_OK_MODE_PAUSED:
		*action = ok_paused_key(menu, key);
		break;
	case ZBL_OK_MODE_DISKS:
		/* The keys wait in the firmware while the disks are read. */
		*action = ZBL_MENU_NONE;
		break;
	case ZBL_OK_MODE_DIRECTORY:
		/* Escape stops the listing; any other key is dropped and it goes on. */
		if (key->kind == ZBL_MENU_KEY_ESCAPE) {
			ok_drop(menu);
			*action = ok_go(menu);
		} else {
			*action = ZBL_MENU_DIRECTORY;
		}

		break;
	case ZBL_OK_MODE_CHOOSING:
		*action = ok_choose_key(menu, key);
		break;
	default:
		*action = ok_prompt_key(menu, key);
		break;
	}

	/* Reports the key used. */
	return 1;
}

/*
 * Shows a text the loader or a change refused; a start asked for on the
 * command line is over then, and its settings are taken back.
 */
void
menu_cli_refused(
	struct zbl_menu *menu,
	const char *text)
{
	struct zbl_ok *ok;
	int flushed;

	/* A start that was refused does not happen. */
	ok = menu->machine->ok;
	if (menu->ok_started) {
		ok_restore(menu);
		menu->ok_started = 0;
	}

	/* A command shows its own output when it is over. */
	if (ok->holding) {
		out_line(ok, text);
		return;
	}

	/* The loader's own words are shown at once, on a new page. */
	zbl_ok_screen_page(&ok->screen);
	out_line(ok, text);
	flushed = ok_flush(ok);
	if (!flushed)
		ok->mode = ZBL_OK_MODE_PAUSED;
}

/*
 * Tells why a start asked for on the command line failed, and goes on at the
 * prompt with the settings as they were.
 */
enum zbl_menu_action
menu_cli_failed(
	struct zbl_menu *menu,
	const char *reason)
{
	struct zbl_ok *ok;
	size_t start;
	size_t end;
	int flushed;

	/* The settings are taken back and nothing is left to run. */
	ok = menu->machine->ok;
	ok_restore(menu);
	menu->ok_started = 0;
	menu->seconds = 0U;
	menu->note[0] = '\0';
	menu->refused = 0;
	ok->job = ZBL_OK_JOB_NONE;
	ok->after = ZBL_MENU_NONE;
	ok->out_length = 0U;
	ok->out_shown = 0U;
	if (reason == NULL)
		reason = "";

	/* The reason, line by line, and an empty line after it. */
	start = 0U;
	for (;;) {
		end = start;
		while (reason[end] != '\0' && reason[end] != '\n')
			end++;

		out_bytes(ok, reason + start, end - start);
		out_end(ok);
		if (reason[end] == '\0')
			break;

		start = end + 1U;
	}

	out_end(ok);

	/* Shows it from the top of a page. */
	zbl_ok_screen_fresh(&ok->screen);
	zbl_ok_screen_page(&ok->screen);
	ok->mode = ZBL_OK_MODE_PROMPT;
	flushed = ok_flush(ok);
	if (!flushed)
		ok->mode = ZBL_OK_MODE_PAUSED;

	/* Reports the rows to draw. */
	return ZBL_MENU_DRAW;
}

/*
 * Whether the command line is shown.
 */
int
zbl_menu_console(
	const struct zbl_menu *menu)
{
	/* It is shown on its screen, which opens only with its storage. */
	if (menu == NULL || menu->screen != ZBL_MENU_CLI || menu->machine->ok == NULL)
		return 0;

	/* Reports the command line. */
	return 1;
}

/*
 * Takes the size of the text screen; another size than before starts the
 * output again with the rows of the first screen.
 */
void
zbl_menu_console_size(
	struct zbl_menu *menu,
	unsigned columns,
	unsigned rows)
{
	const struct zbl_start_screen *start;
	struct zbl_ok *ok;
	struct menu_text text;
	char line[ZBL_OK_COLUMNS_MAX + 1U];
	unsigned row;
	int mark;

	/* The same size keeps the output. */
	if (menu == NULL || menu->machine->ok == NULL)
		return;

	ok = menu->machine->ok;
	if (columns == ok->columns && rows == ok->rows)
		return;

	/* Drops what was still running or waiting. */
	ok_drop(menu);
	ok->columns = columns;
	ok->rows = rows;
	ok->mode = ZBL_OK_MODE_PROMPT;
	zbl_ok_screen_init(&ok->screen, columns, rows);

	/* The rows of the first screen, the logo beside the machine's lines. */
	start = menu->machine->start;
	for (row = 0U; start != NULL && row < start->count && row < ZBL_START_ROWS; row++) {
		mark = ZBL_OK_NO_MARK;
		if (row >= 1U && row <= 5U)
			mark = (int)row - (int)ZBL_START_BANNER;

		zbl_ok_screen_row_add(&ok->screen, start->lines[row], mark);
	}

	/* Then how long the machine still waits. */
	if (menu->seconds != 0U) {
		menu_text_start(&text, line, sizeof(line));
		menu_text(&text, TEXT_SECONDS_HEAD);
		menu_number(&text, menu->seconds);
		menu_text(&text, TEXT_SECONDS_TAIL);
		zbl_ok_screen_row_add(&ok->screen, line, ZBL_OK_NO_MARK);
	}

	/* Where to go from here, once, on two rows when one cannot hold it. */
	if (!ok->hint)
		return;

	ok->hint = 0;
	if (string_length(TEXT_HINT) <= columns) {
		zbl_ok_screen_row_add(&ok->screen, TEXT_HINT, ZBL_OK_NO_MARK);
		return;
	}

	zbl_ok_screen_row_add(&ok->screen, TEXT_HINT_HEAD, ZBL_OK_NO_MARK);
	zbl_ok_screen_row_add(&ok->screen, TEXT_HINT_TAIL, ZBL_OK_NO_MARK);
}

/*
 * Asks for the line that tells of menu and help, under the rows the command
 * line starts with; it is put there when the screen's size is first given.
 */
void
zbl_menu_console_hint(
	struct zbl_menu *menu)
{
	/* Without storage there is no command line to say it on. */
	if (menu == NULL || menu->machine->ok == NULL)
		return;

	menu->machine->ok->hint = 1;
}

/*
 * Gives one row of the command line, from 0 at the top.
 */
void
zbl_menu_console_row(
	const struct zbl_menu *menu,
	unsigned index,
	struct zbl_ok_view *view)
{
	const struct zbl_ok_screen *screen;
	const struct zbl_ok_line *line;
	const char *head;
	struct zbl_ok *ok;
	int console;
	int compiling;

	/* Off the command line every row is empty. */
	screen = NULL;
	line = NULL;
	head = NULL;
	console = zbl_menu_console(menu);
	if (console) {
		ok = menu->machine->ok;
		screen = &ok->screen;

		/* Under the output stands the prompt and the line, or the question of the page. */
		if (ok->mode == ZBL_OK_MODE_PROMPT) {
			head = OK_PROMPT;
			compiling = zbl_ok_forth_compiling(&ok->forth);
			if (compiling)
				head = OK_PROMPT_COMPILING;

			line = &ok->line;
		} else if (ok->mode == ZBL_OK_MODE_PAUSED) {
			head = OK_MORE;
		} else if (ok->mode == ZBL_OK_MODE_DISKS) {
			head = OK_LOOKING;
		} else if (ok->mode == ZBL_OK_MODE_CHOOSING) {
			head = OK_CHOOSE;
		}
	}

	zbl_ok_screen_view(screen, head, line, index, view);
}

/*
 * Whether the last start was asked for on the command line.
 */
int
zbl_menu_console_started(
	const struct zbl_menu *menu)
{
	/* Reports what the command line recorded. */
	if (menu == NULL)
		return 0;

	return menu->ok_started;
}

/*
 * Goes on with a command that is still running.
 */
enum zbl_menu_action
zbl_menu_run(
	struct zbl_menu *menu)
{
	enum zbl_menu_action action;
	int console;

	/* Only a running command goes on. */
	console = zbl_menu_console(menu);
	if (!console || menu->machine->ok->mode != ZBL_OK_MODE_BUSY)
		return ZBL_MENU_NONE;

	action = ok_go(menu);

	/* Reports what the loader does next. */
	return action;
}

/*
 * Whether the disks are to be looked for anew, with a driver on every device,
 * before they are read.
 */
int
zbl_menu_disks_probe(
	const struct zbl_menu *menu)
{
	/* What the command that asked for them wants. */
	if (menu == NULL || menu->machine->ok == NULL)
		return 0;

	return menu->machine->ok->probe;
}

/*
 * Goes on after the disks were read: the command that asked for them is run
 * again, with the table there.
 */
enum zbl_menu_action
zbl_menu_disks_read(
	struct zbl_menu *menu)
{
	struct zbl_ok *ok;
	enum zbl_menu_action action;
	int console;

	/* Only a command waiting for the disks goes on. */
	console = zbl_menu_console(menu);
	if (!console || menu->machine->ok->mode != ZBL_OK_MODE_DISKS)
		return ZBL_MENU_NONE;

	ok = menu->machine->ok;
	ok->disks_known = 1;
	ok->disks_fresh = 1;
	ok->mode = ZBL_OK_MODE_BUSY;
	(void)ok_command_run(menu);
	action = ok_go(menu);

	/* Reports what the loader does next. */
	return action;
}

/*
 * Tells which directory is being listed: a partition of the disks and a
 * path; returns 0 when none is.
 */
int
zbl_menu_directory(
	const struct zbl_menu *menu,
	unsigned *partition,
	struct zbl_ok_text *path)
{
	const struct zbl_ok *ok;
	int console;

	/* Only a listing under way has one. */
	console = zbl_menu_console(menu);
	if (!console || menu->machine->ok->job != ZBL_OK_JOB_DIRECTORY)
		return 0;

	ok = menu->machine->ok;
	*partition = ok->directory_partition;
	path->bytes = ok->job_part;
	path->length = string_length(ok->job_part);

	/* Succeeded: the directory is told. */
	return 1;
}

/*
 * Takes one name of the directory being listed, or its end; returns
 * ZBL_MENU_DIRECTORY when the next one is wanted.
 */
enum zbl_menu_action
zbl_menu_directory_take(
	struct zbl_menu *menu,
	const struct zbl_menu_directory_item *item)
{
	struct zbl_ok *ok;
	struct menu_text text;
	enum zbl_menu_action action;
	char row[ZBL_OK_WAITING_SIZE - 2U];
	int console;
	int said;

	/* Only a listing that waits for a name takes it. */
	console = zbl_menu_console(menu);
	if (!console || menu->machine->ok->mode != ZBL_OK_MODE_DIRECTORY)
		return ZBL_MENU_NONE;

	ok = menu->machine->ok;
	if (ok->job != ZBL_OK_JOB_DIRECTORY || item == NULL)
		return ZBL_MENU_NONE;

	ok->mode = ZBL_OK_MODE_BUSY;
	menu_text_start(&text, row, sizeof(row));
	if (item->ended == ZBL_MENU_DIRECTORY_MORE) {
		menu_disks_row(menu, item, &text);
		out_line(ok, row);
		ok->directory_named = 1;
	} else {
		said = menu_disks_end(menu, item->ended, &text);
		if (said)
			out_line(ok, row);

		ok->job = ZBL_OK_JOB_NONE;
	}

	action = ok_go(menu);

	/* Reports what the loader does next. */
	return action;
}

/*
 * Carries the command line on: the output waiting, an action for the loader,
 * the answer made row by row and then the interpreter, until a page is full,
 * the line is over or it has run for a while.
 */
static enum zbl_menu_action
ok_go(
	struct zbl_menu *menu)
{
	struct zbl_ok *ok;
	struct zbl_ok_text text;
	enum zbl_ok_state state;
	enum zbl_menu_action action;
	size_t taken;
	unsigned turns;
	int flushed;
	int done;

	/* Each round does the first thing still to be done. */
	ok = menu->machine->ok;
	turns = 0U;
	for (;;) {
		/* What was made and is not on the screen yet goes there first. */
		flushed = ok_flush(ok);
		if (!flushed) {
			ok->mode = ZBL_OK_MODE_PAUSED;
			return ZBL_MENU_DRAW;
		}

		/* An action waits until all the output before it is shown. */
		if (ok->after != ZBL_MENU_NONE) {
			action = ok->after;
			ok->after = ZBL_MENU_NONE;
			ok->mode = ZBL_OK_MODE_PROMPT;
			return action;
		}

		/* The next name of a directory comes from the loader. */
		if (ok->job == ZBL_OK_JOB_DIRECTORY) {
			ok->mode = ZBL_OK_MODE_DIRECTORY;
			return ZBL_MENU_DIRECTORY;
		}

		/* Then the next row of a long answer; the list disks are chosen from ends in its question. */
		if (ok->job != ZBL_OK_JOB_NONE) {
			ok_job_next(menu);
			if (ok->mode == ZBL_OK_MODE_CHOOSING)
				return ZBL_MENU_DRAW;

			continue;
		}

		/* A line that runs on lets the loader look at the keys. */
		if (turns >= OK_TURNS) {
			ok->mode = ZBL_OK_MODE_BUSY;
			return ZBL_MENU_RUN;
		}

		turns++;
		state = zbl_ok_forth_step(&ok->forth, OK_STEPS);
		if (state == ZBL_OK_OUTPUT) {
			text = zbl_ok_forth_output(&ok->forth);
			taken = zbl_ok_screen_write(&ok->screen, text.bytes, text.length);
			zbl_ok_forth_taken(&ok->forth, taken);
			if (taken < text.length) {
				ok->mode = ZBL_OK_MODE_PAUSED;
				return ZBL_MENU_DRAW;
			}

			continue;
		}

		if (state == ZBL_OK_COMMAND) {
			done = ok_command_run(menu);
			if (!done) {
				ok->mode = ZBL_OK_MODE_DISKS;
				return ZBL_MENU_DISKS;
			}

			continue;
		}

		if (state == ZBL_OK_RUNNING) {
			ok->mode = ZBL_OK_MODE_BUSY;
			return ZBL_MENU_RUN;
		}

		/* The line is over; the prompt comes back on a row of its own. */
		zbl_ok_screen_fresh(&ok->screen);
		ok->mode = ZBL_OK_MODE_PROMPT;
		return ZBL_MENU_DRAW;
	}
}

/* Keeps the typed line in the output and gives it to the interpreter. */
static enum zbl_menu_action
ok_enter(
	struct zbl_menu *menu)
{
	struct zbl_ok *ok;
	enum zbl_menu_action action;
	const char *head;
	int compiling;

	/* The line stands in the output after its prompt. */
	ok = menu->machine->ok;
	head = OK_PROMPT;
	compiling = zbl_ok_forth_compiling(&ok->forth);
	if (compiling)
		head = OK_PROMPT_COMPILING;

	zbl_ok_screen_keep(&ok->screen, head, &ok->line);
	zbl_ok_forth_line(&ok->forth, ok->line.text, ok->line.length);
	zbl_ok_line_done(&ok->line, 1);

	/* Runs it. */
	action = ok_go(menu);

	/* Reports what the loader does next. */
	return action;
}

/* Takes a key at the end of a page: a page more, a line more or enough. */
static enum zbl_menu_action
ok_paused_key(
	struct zbl_menu *menu,
	const struct zbl_menu_key *key)
{
	struct zbl_ok *ok;
	enum zbl_menu_action action;
	int stop;

	/* Space shows the next page. */
	ok = menu->machine->ok;
	if (key->kind == ZBL_MENU_KEY_CHARACTER && key->character == ' ') {
		zbl_ok_screen_page(&ok->screen);
		action = ok_go(menu);
		return action;
	}

	/* Return shows one row more. */
	if (key->kind == ZBL_MENU_KEY_ENTER) {
		zbl_ok_screen_row_more(&ok->screen);
		action = ok_go(menu);
		return action;
	}

	/* q or Escape stops; any other key does nothing. */
	stop = 0;
	if (key->kind == ZBL_MENU_KEY_ESCAPE)
		stop = 1;

	if (key->kind == ZBL_MENU_KEY_CHARACTER && (key->character == 'q' || key->character == 'Q'))
		stop = 1;

	if (!stop)
		return ZBL_MENU_NONE;

	ok_drop(menu);
	zbl_ok_screen_page(&ok->screen);
	zbl_ok_screen_fresh(&ok->screen);
	action = ok_go(menu);

	/* Reports the prompt to draw. */
	return action;
}

/* Takes a key at the prompt. */
static enum zbl_menu_action
ok_prompt_key(
	struct zbl_menu *menu,
	const struct zbl_menu_key *key)
{
	struct zbl_ok *ok;
	enum zbl_ok_line_result result;
	enum zbl_menu_action action;
	int compiling;

	/* The line takes the keys that edit it. */
	ok = menu->machine->ok;
	result = zbl_ok_line_key(&ok->line, key);
	if (result == ZBL_OK_LINE_CHANGED)
		return ZBL_MENU_DRAW;

	if (result == ZBL_OK_LINE_ENTERED) {
		action = ok_enter(menu);
		return action;
	}

	if (result != ZBL_OK_LINE_ESCAPED)
		return ZBL_MENU_NONE;

	/* Escape ends an open definition, or goes back to the screen left. */
	compiling = zbl_ok_forth_compiling(&ok->forth);
	if (compiling) {
		zbl_ok_forth_stop(&ok->forth);
		action = ok_go(menu);
		return action;
	}

	menu_back(menu);

	/* Reports the screen to draw. */
	return ZBL_MENU_DRAW;
}

/* Drops the line that runs, its output and its action; a start under way is taken back. */
static void
ok_drop(
	struct zbl_menu *menu)
{
	struct zbl_ok *ok;

	/* The interpreter and what it wrote. */
	ok = menu->machine->ok;
	zbl_ok_forth_refuse(&ok->forth, NULL);
	zbl_ok_forth_taken(&ok->forth, ZBL_OK_OUT_MAX);
	ok->out_length = 0U;
	ok->out_shown = 0U;
	ok->job = ZBL_OK_JOB_NONE;
	ok->disks_fresh = 0;

	/* A start not yet given to the loader does not happen. */
	if (ok->after == ZBL_MENU_BOOT) {
		ok_restore(menu);
		menu->ok_started = 0;
	}

	ok->after = ZBL_MENU_NONE;
}

/* Takes the settings back to what they were before the boot command. */
static void
ok_restore(
	struct zbl_menu *menu)
{
	struct zbl_ok *ok;

	/* The choices and the lines changed by hand. */
	ok = menu->machine->ok;
	bytes_copy(&menu->choice, &ok->kept_choice, sizeof(menu->choice));
	bytes_copy(menu->edits, ok->kept_edits, ok->kept_edits_length);
	menu->edits_length = ok->kept_edits_length;
	menu_rebuild(menu);
}

/* Puts the waiting output on the screen; returns 0 when a page is full. */
static int
ok_flush(
	struct zbl_ok *ok)
{
	size_t taken;

	/* The screen takes what fits the page. */
	if (ok->out_shown < ok->out_length) {
		taken = zbl_ok_screen_write(&ok->screen, ok->out + ok->out_shown, ok->out_length - ok->out_shown);
		ok->out_shown += taken;
		if (ok->out_shown < ok->out_length)
			return 0;
	}

	/* All of it is shown, and the room is free again. */
	ok->out_length = 0U;
	ok->out_shown = 0U;
	return 1;
}

/* Makes the next row of a long answer, or ends the answer. */
static void
ok_job_next(
	struct zbl_menu *menu)
{
	struct zbl_ok *ok;

	/* Each answer has its own rows. */
	ok = menu->machine->ok;
	switch (ok->job) {
	case ZBL_OK_JOB_HELP:
		ok_job_help(ok);
		break;
	case ZBL_OK_JOB_WORDS:
		ok_job_words(ok);
		break;
	case ZBL_OK_JOB_SETTINGS:
	case ZBL_OK_JOB_FILES:
		ok_job_rows(menu);
		break;
	case ZBL_OK_JOB_LIST:
		ok_job_list(menu);
		break;
	default:
		ok->job = ZBL_OK_JOB_NONE;
		break;
	}
}

/* Makes the next line of the help, of all of it or of one command. */
static void
ok_job_help(
	struct zbl_ok *ok)
{
	const char *more;
	unsigned index;
	unsigned seen;
	int named;

	/* The whole help, one line at a time. */
	if (ok->job_part[0] == '\0') {
		if (ok->job_row >= OK_HELP_COUNT) {
			ok->job = ZBL_OK_JOB_NONE;
			return;
		}

		out_line(ok, ok_help_lines[ok->job_row].text);
		ok->job_row++;
		return;
	}

	/* The lines of the command asked about. */
	seen = 0U;
	for (index = 0U; index < OK_HELP_COUNT; index++) {
		named = menu_name_is(ok->job_part, string_length(ok->job_part), ok_help_lines[index].command);
		if (!named)
			continue;

		if (seen == ok->job_row) {
			out_line(ok, ok_help_lines[index].text);
			ok->job_row++;
			return;
		}

		seen++;
	}

	/* Then, for boot and setenv, what more there is to say. */
	more = NULL;
	named = menu_name_is(ok->job_part, string_length(ok->job_part), "boot");
	if (named)
		more = TEXT_BOOT_MORE;

	named = menu_name_is(ok->job_part, string_length(ok->job_part), "setenv");
	if (named)
		more = TEXT_SETENV_MORE;

	if (more != NULL && ok->job_row == seen) {
		out_line(ok, more);
		ok->job_row++;
		return;
	}

	ok->job = ZBL_OK_JOB_NONE;
}

/* Makes the next row of words, as many as fit the width without cutting one. */
static void
ok_job_words(
	struct zbl_ok *ok)
{
	const char *name;
	size_t length;

	/* Takes words while the next one fits the row. */
	for (;;) {
		name = zbl_ok_forth_name(&ok->forth, ok->job_row);
		if (name == NULL)
			break;

		length = string_length(name);
		if (ok->out_length != 0U && ok->out_length + 1U + length > ok->screen.columns)
			break;

		if (ok->out_length != 0U)
			out_bytes(ok, " ", 1U);

		out_bytes(ok, name, length);
		ok->job_row++;
	}

	/* No word left ends the list. */
	if (ok->out_length == 0U) {
		ok->job = ZBL_OK_JOB_NONE;
		return;
	}

	out_end(ok);
}

/* Makes the next row of the settings or of the files. */
static void
ok_job_rows(
	struct zbl_menu *menu)
{
	struct zbl_ok *ok;
	int found;

	/* The row is worded straight into the waiting output, leaving room for its end. */
	ok = menu->machine->ok;
	if (ok->job == ZBL_OK_JOB_SETTINGS)
		found = menu_env_row(menu, ok->job_row, ok->out, ZBL_OK_WAITING_SIZE - 1U);
	else
		found = menu_env_file_row(menu, ok->job_part, ok->job_row, ok->out, ZBL_OK_WAITING_SIZE - 1U);

	if (!found) {
		/* A list of files without any says so. */
		if (ok->job == ZBL_OK_JOB_FILES && ok->job_row == 0U)
			out_line(ok, TEXT_NO_FILES);

		ok->job = ZBL_OK_JOB_NONE;
		return;
	}

	ok->out_length = string_length(ok->out);
	out_end(ok);
	ok->job_row++;
}

/* Makes the next row of a list of the disks; the list disks are chosen from then asks. */
static void
ok_job_list(
	struct zbl_menu *menu)
{
	const struct zbl_ok_devices *devices;
	struct zbl_ok *ok;
	int found;

	/* The row is worded straight into the waiting output, leaving room for its end. */
	ok = menu->machine->ok;
	devices = menu->machine->devices;
	found = zbl_ok_list_row(devices, &ok->request, ok->job_row, ok->out);
	if (found) {
		ok->out_length = string_length(ok->out);
		out_end(ok);
		ok->job_row++;
		return;
	}

	ok->job = ZBL_OK_JOB_NONE;
	if (ok->request.list == ZBL_OK_LIST_SHOW_DISKS && devices != NULL && devices->disk_count != 0U)
		ok->mode = ZBL_OK_MODE_CHOOSING;
}

/* Does the command the interpreter handed over; returns 0, having done nothing, when the disks are to be read first. */
static int
ok_command_run(
	struct zbl_menu *menu)
{
	struct zbl_ok *ok;
	struct zbl_ok_text argument;
	char line[ZBL_OK_LINE_MAX + 1U];
	unsigned command;
	size_t length;
	int wants;

	/* The interpreter's storage changes with its next call, so the text is copied. */
	ok = menu->machine->ok;
	command = zbl_ok_forth_command(&ok->forth, &argument);
	length = argument.length;
	if (length > ZBL_OK_LINE_MAX)
		length = ZBL_OK_LINE_MAX;

	text_copy(line, sizeof(line), argument.bytes, length);
	argument.bytes = line;
	argument.length = length;

	/* Nothing is shown or changed before the disks a command needs are read. */
	wants = command_wants_disks(menu, command, argument);
	if (wants) {
		ok->probe = command == OK_COMMAND_PROBE_SCSI || command == OK_COMMAND_PROBE_SCSI_ALL;
		return 0;
	}

	/* The command's words start on a row of their own, and are shown when it is over. */
	zbl_ok_screen_fresh(&ok->screen);
	ok->holding = 1;
	switch (command) {
	case OK_COMMAND_BOOT:
		command_boot(menu, argument);
		break;
	case OK_COMMAND_PRINTENV:
		command_printenv(menu, argument);
		break;
	case OK_COMMAND_SETENV:
		command_setenv(menu, argument);
		break;
	case OK_COMMAND_UNSETENV:
		command_unsetenv(menu, argument);
		break;
	case OK_COMMAND_SET_DEFAULT:
		command_set_default(menu, argument);
		break;
	case OK_COMMAND_SET_DEFAULTS:
		command_set_defaults(menu);
		break;
	case OK_COMMAND_BEFORE:
		command_before(menu);
		break;
	case OK_COMMAND_SAVE:
		command_save(menu);
		break;
	case OK_COMMAND_DIR:
		command_dir(menu, argument);
		break;
	case OK_COMMAND_PROBE_SCSI:
	case OK_COMMAND_PROBE_SCSI_ALL:
		command_list(menu, ZBL_OK_LIST_PROBE);
		break;
	case OK_COMMAND_PARTITIONS:
		command_partitions(menu, argument);
		break;
	case OK_COMMAND_SHOW_DISKS:
		command_list(menu, ZBL_OK_LIST_SHOW_DISKS);
		break;
	case OK_COMMAND_DEVALIAS:
		command_list(menu, ZBL_OK_LIST_ALIASES);
		break;
	case OK_COMMAND_SHOW_DEVS:
		command_list(menu, ZBL_OK_LIST_DEVICES);
		break;
	case OK_COMMAND_BANNER:
		command_banner(menu);
		break;
	case OK_COMMAND_MENU:
		command_end(menu);
		menu_back(menu);
		ok->after = ZBL_MENU_DRAW;
		break;
	case OK_COMMAND_RESET_ALL:
		command_end(menu);
		ok->after = ZBL_MENU_RESTART;
		break;
	case OK_COMMAND_POWER_OFF:
		command_end(menu);
		ok->after = ZBL_MENU_POWER_OFF;
		break;
	case OK_COMMAND_WORDS:
		command_job(menu, ZBL_OK_JOB_WORDS, argument);
		break;
	case OK_COMMAND_HELP:
		command_help(menu, argument);
		break;
	default:
		break;
	}

	ok->holding = 0;
	ok->disks_fresh = 0;

	/* Succeeded: the command is done. */
	return 1;
}

/* Reports whether a command needs the disks read before it can be done. */
static int
command_wants_disks(
	const struct zbl_menu *menu,
	unsigned command,
	struct zbl_ok_text argument)
{
	const struct zbl_ok *ok;
	struct zbl_ok_text words[2];
	struct zbl_ok_text name;
	struct zbl_ok_text value;
	size_t position;
	unsigned count;
	unsigned index;
	int split;
	int shaped;
	int wanted;
	int named;
	int more;

	/* A loader without a table has no disks to read. */
	if (menu->machine->devices == NULL)
		return 0;

	/* The lists without an argument read the disks anew. */
	ok = menu->machine->ok;
	switch (command) {
	case OK_COMMAND_PROBE_SCSI:
	case OK_COMMAND_PROBE_SCSI_ALL:
	case OK_COMMAND_SHOW_DISKS:
	case OK_COMMAND_DEVALIAS:
	case OK_COMMAND_SHOW_DEVS:
		return !ok->disks_fresh;
	case OK_COMMAND_PARTITIONS:
		if (argument.length == 0U)
			return !ok->disks_fresh;

		return !ok->disks_known;
	default:
		break;
	}

	/* The others use the table there is, once it was read. */
	if (ok->disks_known)
		return 0;

	if (command == OK_COMMAND_DIR) {
		shaped = menu_env_disk_shaped(argument);
		return shaped;
	}

	if (command == OK_COMMAND_BOOT) {
		split = boot_words(argument, words, &count);
		if (!split)
			return 0;

		for (index = 0U; index < count; index++) {
			wanted = menu_env_disks_wanted(menu, words[index]);
			if (wanted)
				return 1;
		}

		return 0;
	}

	if (command != OK_COMMAND_SETENV)
		return 0;

	/* setenv of the system or the kernel, whose value names a disk. */
	position = 0U;
	more = word_next(argument, &position, &name);
	if (!more)
		return 0;

	named = word_is(name, "boot-device");
	if (!named)
		named = word_is(name, "boot-file");

	more = word_next(argument, &position, &value);
	if (!named || !more)
		return 0;

	wanted = menu_env_disks_wanted(menu, value);

	/* Reports what the value needs. */
	return wanted;
}

/* Shows one of the lists of the disks. */
static void
command_list(
	struct zbl_menu *menu,
	enum zbl_ok_list list)
{
	struct zbl_ok *ok;

	/* Every disk, the root of the next start marked. */
	ok = menu->machine->ok;
	ok->request.list = list;
	ok->request.disk = ZBL_OK_DISK_MAX;
	ok->request.partition = 0U;
	ok->request.marked = menu_disks_marked(menu);
	ok->job = ZBL_OK_JOB_LIST;
	ok->job_row = 0U;
}

/* partitions [DISK[:N]]: every partition, one disk's, or all about one. */
static void
command_partitions(
	struct zbl_menu *menu,
	struct zbl_ok_text argument)
{
	struct zbl_ok *ok;
	struct menu_text why;
	char why_bytes[ZBL_MENU_TEXT_SIZE];
	int done;

	/* Reads what is asked for. */
	ok = menu->machine->ok;
	menu_text_start(&why, why_bytes, sizeof(why_bytes));
	done = menu_disks_partitions(menu, argument, &why);
	if (!done) {
		out_line(ok, why_bytes);
		return;
	}

	ok->job = ZBL_OK_JOB_LIST;
	ok->job_row = 0U;
}

/* dir [PART] or dir DISK[:N][,PATH]: the kernels and images, or a partition's directory. */
static void
command_dir(
	struct zbl_menu *menu,
	struct zbl_ok_text argument)
{
	struct zbl_ok *ok;
	struct menu_text why;
	char why_bytes[ZBL_MENU_TEXT_SIZE];
	int shaped;
	int done;

	/* A word that is not a disk's narrows the list of files. */
	shaped = menu_env_disk_shaped(argument);
	if (!shaped) {
		command_job(menu, ZBL_OK_JOB_FILES, argument);
		return;
	}

	ok = menu->machine->ok;
	menu_text_start(&why, why_bytes, sizeof(why_bytes));
	done = menu_disks_directory(menu, argument, &why);
	if (!done) {
		out_line(ok, why_bytes);
		return;
	}

	ok->job = ZBL_OK_JOB_DIRECTORY;
	ok->job_row = 0U;
}

/* Takes a key at the question under the list of the disks. */
static enum zbl_menu_action
ok_choose_key(
	struct zbl_menu *menu,
	const struct zbl_menu_key *key)
{
	struct zbl_ok *ok;
	struct menu_text path;
	enum zbl_menu_action action;
	char path_bytes[ZBL_OK_PATH_SIZE];
	char letter[2];
	int chosen;
	int quit;

	/* A letter of the list chooses its disk; q, Escape and Return none. */
	ok = menu->machine->ok;
	chosen = 0;
	quit = 0;
	letter[0] = '\0';
	letter[1] = '\0';
	menu_text_start(&path, path_bytes, sizeof(path_bytes));
	if (key->kind == ZBL_MENU_KEY_CHARACTER) {
		letter[0] = key->character;
		chosen = menu_disks_letter(menu, key->character, &path);
		quit = key->character == 'q' || key->character == 'Q';
	}

	if (key->kind == ZBL_MENU_KEY_ESCAPE || key->kind == ZBL_MENU_KEY_ENTER)
		quit = 1;

	if (!chosen && !quit)
		return ZBL_MENU_NONE;

	/* The question stays with the letter typed, and the line goes on after it. */
	zbl_ok_screen_page(&ok->screen);
	out_bytes(ok, OK_CHOOSE, sizeof(OK_CHOOSE) - 1U);
	out_bytes(ok, letter, string_length(letter));
	out_end(ok);
	if (chosen) {
		zbl_ok_line_cut_set(&ok->line, path_bytes, path.length);
		out_bytes(ok, path_bytes, path.length);
		out_line(ok, TEXT_CHOSEN_HEAD);
	}

	ok->mode = ZBL_OK_MODE_BUSY;
	action = ok_go(menu);

	/* Reports what the loader does next. */
	return action;
}

/* boot [DEVICE] [FILE] [console] [NAME=VALUE ...]: starts once, with changes for this start only. */
static void
command_boot(
	struct zbl_menu *menu,
	struct zbl_ok_text argument)
{
	struct zbl_ok *ok;
	struct zbl_ok_text words[2];
	struct zbl_ok_text word;
	struct zbl_ok_text device_value;
	struct zbl_ok_text device_part;
	struct zbl_ok_text file_value;
	struct zbl_ok_text file_part;
	struct zbl_ok_text option;
	struct zbl_ok_text normal;
	struct menu_system system;
	struct menu_text why;
	struct menu_text text;
	enum menu_env_word kind;
	char why_bytes[ZBL_MENU_TEXT_SIZE];
	char device[ZBL_OK_LINE_MAX + 1U];
	char file[ZBL_OK_LINE_MAX + 1U];
	char room[ZBL_OK_LINE_MAX + 1U];
	char args[ZBL_OK_LINE_MAX + 1U];
	size_t position;
	unsigned count;
	int startable;
	int console;
	int has_equal;
	int split;
	int more;
	int done;

	/* Nothing after boot on the line is run. */
	command_end(menu);

	/* Splits the words. */
	ok = menu->machine->ok;
	split = boot_words(argument, words, &count);
	if (!split) {
		out_line(ok, TEXT_BOOT_USAGE);
		return;
	}

	/* What the line adds to the start, as the line of a refused start shows it. */
	boot_added(argument, args, sizeof(args));

	/* Keeps the settings as they are, to take back when the start does not happen. */
	boot_keep(menu);

	/* Tells a device from a file by the first word. */
	device_value.bytes = "";
	device_value.length = 0U;
	device_part = device_value;
	file_value = device_value;
	file_part = device_value;
	if (count != 0U) {
		normal = menu_disks_short(menu, words[0], room, sizeof(room));
		kind = menu_env_boot_word(menu, normal, &device_part, &file_part);
		if (kind != MENU_ENV_WORD_DEVICE && count == 2U) {
			out_line(ok, TEXT_BOOT_USAGE);
			return;
		}

		if (kind == MENU_ENV_WORD_DEVICE) {
			device_value = words[0];
			device_part = words[0];
			if (count == 2U) {
				file_value = words[1];
				file_part = words[1];
			}
		} else if (kind == MENU_ENV_WORD_FILE) {
			file_value = words[0];
			file_part = words[0];
		} else {
			device_value = device_part;
			file_value = words[0];
		}
	}

	/* What the line of the start shows before anything changes: the device typed or the root now, and the file typed. */
	text_copy(device, sizeof(device), device_part.bytes, device_part.length);
	if (device_part.length == 0U) {
		word.bytes = "boot-device";
		word.length = sizeof("boot-device") - 1U;
		menu_text_start(&text, device, sizeof(device));
		(void)menu_env_get(menu, word, &text);
	}

	text_copy(file, sizeof(file), file_part.bytes, file_part.length);

	/* The device, then the file. */
	menu_text_start(&why, why_bytes, sizeof(why_bytes));
	if (device_value.length != 0U) {
		done = menu_env_device(menu, device_value, &why);
		if (!done) {
			command_boot_failed(menu, device, file, args, why_bytes, TEXT_CANNOT_OPEN_DEVICE);
			return;
		}
	}

	if (file_value.length != 0U) {
		done = menu_env_file(menu, file_value, &why);
		if (!done) {
			command_boot_failed(menu, device, file, args, why_bytes, TEXT_CANNOT_OPEN_FILE);
			return;
		}
	}

	/* A root of another disk needs a kernel of the loader's disk. */
	startable = boot_startable(menu);
	if (device_value.length != 0U && !startable) {
		menu_system_effective(menu, &system);
		menu_text_start(&why, why_bytes, sizeof(why_bytes));
		menu_text(&why, "Name a kernel of ");
		loader_word(menu, &why);
		menu_text(&why, " too: boot ");
		(void)menu_disks_name(menu, &system, &why);
		menu_text(&why, " ");
		loader_word(menu, &why);
		menu_text(&why, ",NAME");
		command_boot_failed(menu, device, file, args, why_bytes, TEXT_CANNOT_OPEN_DEVICE);
		return;
	}

	/*
	 * Then the lines given by name and the word for the console, in the
	 * order typed, so that the later one of a name wins; a refusal of one
	 * says why and no more.
	 */
	position = 0U;
	for (;;) {
		more = word_next(argument, &position, &option);
		if (!more)
			break;

		console = word_is(option, TEXT_BOOT_CONSOLE);
		if (console) {
			option.bytes = BOOT_CONSOLE_LINE;
			option.length = sizeof(BOOT_CONSOLE_LINE) - 1U;
		}

		/* A word without '=' is the device or the file, taken above. */
		has_equal = word_has_equal(option);
		if (!has_equal)
			continue;

		done = menu_env_option(menu, option.bytes, option.length, &why);
		if (!done) {
			if (why.length != 0U)
				out_line(ok, why_bytes);

			ok_restore(menu);
			return;
		}
	}

	menu_rebuild(menu);
	command_boot_start(menu);
}

/* Starts the settings made when nothing stops them, saying what is started. */
static void
command_boot_start(
	struct zbl_menu *menu)
{
	const struct zbl_uefi_root_config *root;
	const struct zbl_uefi_kern_config *configuration;
	struct zbl_ok *ok;
	struct zbl_config_report report;
	struct menu_system system;
	struct zbl_ok_text name;
	struct menu_text text;
	int other;
	char device[ZBL_OK_LINE_MAX + 1U];
	char file[ZBL_KERN_CONFIG_KERNEL_PATH_STORAGE_SIZE + ZBL_OK_PATH_SIZE];
	char line[ZBL_OK_WAITING_SIZE - 2U];
	int passed;

	/* What stops a start says why. */
	ok = menu->machine->ok;
	passed = 0;
	if (menu->problem == MENU_PROBLEM_NONE || menu->problem == MENU_PROBLEM_NOT_SAVABLE)
		passed = zbl_config_check(menu->made.text, menu->made.size, ZBL_CONFIG_FOR_BOOT, menu->machine->uuid, &menu->workspace, &report);

	if (!passed) {
		problem_line(menu);
		ok_restore(menu);
		return;
	}

	/* The device the kernel is on: the root, or the loader's partition; a root of another disk is named with the kernel's. */
	root = &menu->workspace.root;
	configuration = &menu->workspace.configuration;
	menu_system_effective(menu, &system);
	other = menu_disks_other(&system) && !root->kernel_on_root;
	menu_text_start(&text, device, sizeof(device));
	if (root->kernel_on_root || other) {
		name.bytes = "boot-device";
		name.length = sizeof("boot-device") - 1U;
		(void)menu_env_get(menu, name, &text);
	} else {
		loader_word(menu, &text);
	}

	/* The kernel's path from the top of its volume. */
	menu_text_start(&text, file, sizeof(file));
	if (other) {
		loader_word(menu, &text);
		menu_text(&text, ",");
	}

	if (configuration->kernel_path[0] != '/')
		menu_text(&text, "/");

	menu_text(&text, configuration->kernel_path);

	/* The line of the start, then the loader starts it. */
	zbl_start_boot_line(line, sizeof(line), device, file, configuration->parameter_record.text);
	out_line(ok, line);
	menu->result = &menu->made;
	menu->ok_started = 1;
	ok->after = ZBL_MENU_BOOT;
}

/* Tells a start refused for its device or its file, and takes the settings back. */
static void
command_boot_failed(
	struct zbl_menu *menu,
	const char *device,
	const char *file,
	const char *args,
	const char *why,
	const char *tail)
{
	struct zbl_ok *ok;
	char line[ZBL_OK_WAITING_SIZE - 2U];

	/* The line of what was asked for stands before any other word. */
	ok = menu->machine->ok;
	zbl_start_boot_line(line, sizeof(line), device, file, args);
	out_front(ok, line);
	if (why[0] != '\0')
		out_line(ok, why);

	out_end(ok);
	out_line(ok, tail);
	out_end(ok);

	ok_restore(menu);
}

/*
 * Splits the words of boot: at most two before the first "name=value", and
 * only those after it; "console" may stand anywhere and is none of them.
 * Returns 0 for another form.
 */
static int
boot_words(
	struct zbl_ok_text argument,
	struct zbl_ok_text words[2],
	unsigned *count)
{
	struct zbl_ok_text word;
	size_t position;
	int option_seen;
	int has_equal;
	int console;
	int more;

	/* Takes each word in turn. */
	position = 0U;
	*count = 0U;
	option_seen = 0;
	for (;;) {
		more = word_next(argument, &position, &word);
		if (!more)
			break;

		console = word_is(word, TEXT_BOOT_CONSOLE);
		if (console)
			continue;

		has_equal = word_has_equal(word);
		if (!option_seen && !has_equal && *count < 2U) {
			words[*count] = word;
			(*count)++;
			continue;
		}

		if (!has_equal)
			return 0;

		option_seen = 1;
	}

	/* Succeeded: the words are split. */
	return 1;
}

/*
 * Writes the words of boot that are neither a device nor a file, "console"
 * and "name=value", as typed and a space apart.
 */
static void
boot_added(
	struct zbl_ok_text argument,
	char *added,
	size_t size)
{
	struct zbl_ok_text word;
	struct menu_text text;
	size_t position;
	int has_equal;
	int console;
	int more;

	/* Takes each word in turn. */
	menu_text_start(&text, added, size);
	position = 0U;
	for (;;) {
		more = word_next(argument, &position, &word);
		if (!more)
			break;

		console = word_is(word, TEXT_BOOT_CONSOLE);
		has_equal = word_has_equal(word);
		if (!console && !has_equal)
			continue;

		if (text.length != 0U)
			menu_text(&text, " ");

		menu_text_bytes(&text, word.bytes, word.length);
	}
}

/* Keeps the choices and the lines changed by hand as they are, for ok_restore. */
static void
boot_keep(
	struct zbl_menu *menu)
{
	struct zbl_ok *ok;

	/* A copy of both. */
	ok = menu->machine->ok;
	bytes_copy(&ok->kept_choice, &menu->choice, sizeof(ok->kept_choice));
	bytes_copy(ok->kept_edits, menu->edits, menu->edits_length);
	ok->kept_edits_length = menu->edits_length;
}

/* Reports whether the root of the settings can be started: one of another disk only with a kernel of the loader's. */
static int
boot_startable(
	const struct zbl_menu *menu)
{
	struct menu_system system;
	struct menu_kernel kernel;
	int other;

	/* A root of the loader's disk needs nothing more. */
	menu_system_effective(menu, &system);
	other = menu_disks_other(&system);
	if (!other)
		return 1;

	menu_kernel_shown(menu, &kernel);

	/* Reports whether the kernel is the loader's. */
	return kernel.place == ZBL_BOOT_PLACE_FAT;
}

/* Writes the loader's partition: disk0, with its number when it is known. */
static void
loader_word(
	const struct zbl_menu *menu,
	struct menu_text *text)
{
	/* The disk the loader is on. */
	menu_text(text, "disk0");
	if (menu->machine->boot_partition == 0U)
		return;

	menu_text(text, ":");
	menu_number(text, menu->machine->boot_partition);
}

/* printenv [NAME]: the table of the settings, or one of them. */
static void
command_printenv(
	struct zbl_menu *menu,
	struct zbl_ok_text argument)
{
	/* Without a name the table is made row by row. */
	if (argument.length == 0U) {
		command_job(menu, ZBL_OK_JOB_SETTINGS, argument);
		return;
	}

	value_line(menu, argument, 1);
}

/* setenv NAME VALUE: changes a setting for this start. */
static void
command_setenv(
	struct zbl_menu *menu,
	struct zbl_ok_text argument)
{
	struct zbl_ok_text name;
	struct zbl_ok_text value;
	struct menu_text why;
	char why_bytes[ZBL_MENU_TEXT_SIZE];
	size_t position;
	size_t start;
	int system_set;
	int startable;
	int more;
	int done;

	/* The first word is the name, and the rest of the line the value. */
	position = 0U;
	more = word_next(argument, &position, &name);
	start = position;
	while (start < argument.length && (argument.bytes[start] == ' ' || argument.bytes[start] == '\t'))
		start++;

	if (!more || start >= argument.length) {
		out_line(menu->machine->ok, TEXT_SETENV_USAGE);
		return;
	}

	value.bytes = argument.bytes + start;
	value.length = argument.length - start;

	/* Changes it, and shows what it is now. */
	boot_keep(menu);
	menu_text_start(&why, why_bytes, sizeof(why_bytes));
	done = menu_env_set(menu, name, value, &why);
	if (!done) {
		if (why.length != 0U)
			out_line(menu->machine->ok, why_bytes);

		return;
	}

	/* A root of another disk waits for a kernel of the loader's disk. */
	system_set = word_is(name, "boot-device");
	startable = boot_startable(menu);
	if (system_set && !startable) {
		ok_restore(menu);
		menu_text_start(&why, why_bytes, sizeof(why_bytes));
		menu_text(&why, "Choose a kernel of ");
		loader_word(menu, &why);
		menu_text(&why, " first: setenv boot-file ");
		loader_word(menu, &why);
		menu_text(&why, ",NAME");
		out_line(menu->machine->ok, why_bytes);
		return;
	}

	value_line(menu, name, 1);
	problem_line(menu);
}

/* unsetenv NAME: takes a setting away for this start. */
static void
command_unsetenv(
	struct zbl_menu *menu,
	struct zbl_ok_text argument)
{
	static const char *const chosen[] = { "boot-device", "boot-file", "data-file" };
	struct zbl_ok *ok;
	struct zbl_ok_text name;
	size_t position;
	unsigned index;
	int has_equal;
	int more;
	int named;
	int taken;

	/* One word that is a name. */
	ok = menu->machine->ok;
	position = 0U;
	more = word_next(argument, &position, &name);
	has_equal = 0;
	if (more)
		has_equal = word_has_equal(name);

	if (!more || has_equal || position < argument.length) {
		out_line(ok, TEXT_UNSETENV_USAGE);
		return;
	}

	/* The three names that choose are taken back, not away. */
	for (index = 0U; index < sizeof(chosen) / sizeof(chosen[0]); index++) {
		named = word_is(name, chosen[index]);
		if (!named)
			continue;

		out_bytes(ok, name.bytes, name.length);
		out_line(ok, TEXT_CANNOT_TAKE_AWAY);
		return;
	}

	/* Any other line is taken out; a refusal is already shown. */
	taken = menu_edit_unset(menu, name.bytes, name.length);
	if (!taken)
		return;

	menu_rebuild(menu);
	problem_line(menu);
}

/* set-default NAME: takes a setting back to the saved one. */
static void
command_set_default(
	struct zbl_menu *menu,
	struct zbl_ok_text argument)
{
	struct zbl_ok_text name;
	struct menu_text why;
	char why_bytes[ZBL_MENU_TEXT_SIZE];
	size_t position;
	int more;
	int done;

	/* One word that is a name. */
	position = 0U;
	more = word_next(argument, &position, &name);
	if (!more || position < argument.length) {
		out_line(menu->machine->ok, TEXT_SET_DEFAULT_USAGE);
		return;
	}

	menu_text_start(&why, why_bytes, sizeof(why_bytes));
	done = menu_env_default(menu, name, &why);
	if (!done) {
		if (why.length != 0U)
			out_line(menu->machine->ok, why_bytes);

		return;
	}

	/* A name without a value now is told by silence. */
	value_line(menu, name, 0);
	problem_line(menu);
}

/* set-defaults: takes all the settings back to the saved ones. */
static void
command_set_defaults(
	struct zbl_menu *menu)
{
	/* Without saved settings there is nothing to take. */
	if (menu->machine->saved == NULL) {
		out_line(menu->machine->ok, TEXT_NO_SAVED);
		return;
	}

	menu_base_set(menu, menu->machine->saved);
	out_line(menu->machine->ok, TEXT_ALL_SAVED);
}

/* before: takes the settings saved before, as the row of the same name does. */
static void
command_before(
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
		out_line(menu->machine->ok, TEXT_NO_OTHER);
		return;
	}

	menu_base_set(menu, menu->machine->before);
	out_line(menu->machine->ok, TEXT_CHOSEN);
}

/* save: goes to the screen that saves, when saving can be done. */
static void
command_save(
	struct zbl_menu *menu)
{
	struct zbl_ok *ok;
	enum zbl_menu_action action;

	/* What stops a save says why. */
	ok = menu->machine->ok;
	if (menu->problem != MENU_PROBLEM_NONE) {
		out_line(ok, menu->problem_text);
		return;
	}

	/* So does a machine that cannot save. */
	if (!menu->machine->may_save) {
		out_line(ok, TEXT_CANNOT_SAVE);
		return;
	}

	/* Asks on the screen that saves. */
	command_end(menu);
	action = menu_go(menu, ZBL_MENU_SAVE);
	ok->after = action;
}

/* banner: the rows that say what the machine is, again. */
static void
command_banner(
	struct zbl_menu *menu)
{
	const struct zbl_start_screen *banner;
	struct zbl_ok *ok;
	unsigned row;
	int mark;

	/* Adds each row with its part of the logo. */
	ok = menu->machine->ok;
	banner = menu->machine->banner;
	if (banner == NULL)
		return;

	for (row = 0U; row < banner->count && row < ZBL_START_ROWS; row++) {
		mark = ZBL_OK_NO_MARK;
		if (row >= 1U && row <= 5U)
			mark = (int)row - (int)ZBL_START_BANNER;

		zbl_ok_screen_row_add(&ok->screen, banner->lines[row], mark);
	}
}

/* Starts an answer made row by row. */
static void
command_job(
	struct zbl_menu *menu,
	enum zbl_ok_job job,
	struct zbl_ok_text part)
{
	struct zbl_ok *ok;

	/* The rows are made as the screen takes them. */
	ok = menu->machine->ok;
	ok->job = job;
	ok->job_row = 0U;
	text_copy(ok->job_part, sizeof(ok->job_part), part.bytes, part.length);
}

/* help [NAME]: all commands, or one, or what else the name is. */
static void
command_help(
	struct zbl_menu *menu,
	struct zbl_ok_text argument)
{
	struct zbl_ok *ok;
	const char *name;
	unsigned index;
	int named;

	/* Without a name, or with a command's, the lines are made row by row. */
	ok = menu->machine->ok;
	if (argument.length == 0U) {
		command_job(menu, ZBL_OK_JOB_HELP, argument);
		return;
	}

	/* probe-scsi-all is told with probe-scsi. */
	named = menu_name_is(argument.bytes, argument.length, "probe-scsi-all");
	if (named) {
		argument.bytes = "probe-scsi";
		argument.length = sizeof("probe-scsi") - 1U;
	}

	for (index = 0U; index < OK_COMMAND_COUNT; index++) {
		named = menu_name_is(argument.bytes, argument.length, ok_commands[index].name);
		if (named) {
			command_job(menu, ZBL_OK_JOB_HELP, argument);
			return;
		}
	}

	/* Any other word is one of Forth, or none. */
	out_bytes(ok, argument.bytes, argument.length);
	for (index = 0U;; index++) {
		name = zbl_ok_forth_name(&ok->forth, index);
		if (name == NULL)
			break;

		named = menu_name_is(argument.bytes, argument.length, name);
		if (named) {
			out_line(ok, TEXT_FORTH_WORD);
			return;
		}
	}

	out_line(ok, TEXT_UNKNOWN_WORD);
}

/* Drops the rest of the line, after a command that ends it. */
static void
command_end(
	struct zbl_menu *menu)
{
	/* The interpreter is ready for the next line. */
	zbl_ok_forth_refuse(&menu->machine->ok->forth, NULL);
}

/* Writes "NAME = VALUE", or that the name is not set when tell_unset asks for it. */
static void
value_line(
	struct zbl_menu *menu,
	struct zbl_ok_text name,
	int tell_unset)
{
	struct zbl_ok *ok;
	struct menu_text text;
	size_t before;
	int set;

	/* Words the name and its value into the waiting output. */
	ok = menu->machine->ok;
	before = ok->out_length;
	menu_text_start(&text, ok->out + before, ZBL_OK_WAITING_SIZE - 1U - before);
	menu_text_bytes(&text, name.bytes, name.length);
	menu_text(&text, " = ");
	set = menu_env_get(menu, name, &text);
	if (!set) {
		if (!tell_unset)
			return;

		menu_text_start(&text, ok->out + before, ZBL_OK_WAITING_SIZE - 1U - before);
		menu_text_bytes(&text, name.bytes, name.length);
		menu_text(&text, TEXT_NOT_SET);
	}

	ok->out_length = before + text.length;
	out_end(ok);
}

/* Says what stops the settings from starting, when something does. */
static void
problem_line(
	struct zbl_menu *menu)
{
	/* Settings that only cannot be saved still start. */
	if (menu->problem == MENU_PROBLEM_NONE || menu->problem == MENU_PROBLEM_NOT_SAVABLE)
		return;

	out_line(menu->machine->ok, menu->problem_text);
}

/* Adds a line to the waiting output. */
static void
out_line(
	struct zbl_ok *ok,
	const char *string)
{
	/* The text, then its end. */
	out_bytes(ok, string, string_length(string));
	out_end(ok);
}

/* Adds bytes to the waiting output; what does not fit before a line's end is cut. */
static void
out_bytes(
	struct zbl_ok *ok,
	const char *bytes,
	size_t length)
{
	size_t index;

	/* The last byte of the room is kept for an end of line. */
	for (index = 0U; index < length && ok->out_length < ZBL_OK_WAITING_SIZE - 1U; index++) {
		ok->out[ok->out_length] = bytes[index];
		ok->out_length++;
	}
}

/* Ends a line of the waiting output. */
static void
out_end(
	struct zbl_ok *ok)
{
	/* A full room keeps its last byte for this. */
	if (ok->out_length >= ZBL_OK_WAITING_SIZE)
		return;

	ok->out[ok->out_length] = '\n';
	ok->out_length++;
}

/* Puts a line before the waiting output, which has not been shown yet. */
static void
out_front(
	struct zbl_ok *ok,
	const char *string)
{
	size_t length;
	size_t move;
	size_t index;

	/* Makes room for the line and its end. */
	length = string_length(string);
	if (length > ZBL_OK_WAITING_SIZE - 1U)
		length = ZBL_OK_WAITING_SIZE - 1U;

	move = ok->out_length;
	if (move > ZBL_OK_WAITING_SIZE - length - 1U)
		move = ZBL_OK_WAITING_SIZE - length - 1U;

	for (index = move; index > 0U; index--)
		ok->out[length + index] = ok->out[index - 1U];

	/* Writes it in front. */
	for (index = 0U; index < length; index++)
		ok->out[index] = string[index];

	ok->out[length] = '\n';
	ok->out_length = length + 1U + move;
}

/* Takes the next word between blanks from a position it moves past it; returns 0 when there is none. */
static int
word_next(
	struct zbl_ok_text line,
	size_t *position,
	struct zbl_ok_text *word)
{
	size_t start;
	size_t end;

	/* Passes the blanks before it. */
	start = *position;
	while (start < line.length && (line.bytes[start] == ' ' || line.bytes[start] == '\t'))
		start++;

	if (start >= line.length) {
		*position = line.length;
		return 0;
	}

	/* Takes the bytes up to the next blank. */
	end = start;
	while (end < line.length && line.bytes[end] != ' ' && line.bytes[end] != '\t')
		end++;

	word->bytes = line.bytes + start;
	word->length = end - start;
	*position = end;

	/* Succeeded: a word was taken. */
	return 1;
}

/* Reports whether a word has a '='. */
static int
word_has_equal(
	struct zbl_ok_text word)
{
	size_t index;

	/* Looks at each byte. */
	for (index = 0U; index < word.length; index++) {
		if (word.bytes[index] == '=')
			return 1;
	}

	/* Reports none. */
	return 0;
}

/* Reports whether a word is a string, the case mattering. */
static int
word_is(
	struct zbl_ok_text word,
	const char *string)
{
	size_t index;

	/* Compares each byte, and the string must end with them. */
	for (index = 0U; index < word.length; index++) {
		if (string[index] != word.bytes[index] || string[index] == '\0')
			return 0;
	}

	if (string[word.length] != '\0')
		return 0;

	/* Reports the same word. */
	return 1;
}

/* Copies bytes into a terminated string, cut to its room. */
static void
text_copy(
	char *destination,
	size_t size,
	const char *bytes,
	size_t length)
{
	size_t index;

	/* Copies what fits before the NUL. */
	if (length > size - 1U)
		length = size - 1U;

	for (index = 0U; index < length; index++)
		destination[index] = bytes[index];

	destination[length] = '\0';
}

/* Copies bytes, one at a time. */
static void
bytes_copy(
	void *destination,
	const void *source,
	size_t size)
{
	unsigned char *to;
	const unsigned char *from;
	size_t index;

	/* The loader has no memcpy. */
	to = destination;
	from = source;
	for (index = 0U; index < size; index++)
		to[index] = from[index];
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
