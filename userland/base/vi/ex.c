/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The entry of the ex commands: the command a colon runs in the screen
 * editor, the starting values of the edit options and the file status.
 */

#include "userland/base/vi/vi.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/ioctl.h>
#include <unistd.h>
#endif

/* The number of lines a window has when the terminal does not say. */
#define EX_DEFAULT_ROWS 24L

static long ex_terminal_rows(void);

/*
 * Runs one command line typed after a colon in the screen editor.
 *
 * Errors and information appear on the message line.
 */
void
vi_ex_command(
	struct vi_editor *editor,
	const char *line)
{
	/* Runs the commands of the line. */
	(void)ex_execute(editor, line, 0);

	/* The commands may have left the cursor past the end of a shorter buffer. */
	vi_cursor_clamp(editor);
}

/*
 * Gives the edit options the values the standard names, and the window
 * the size of the terminal that LINES names, or the terminal's own, or 24
 * lines.  The values are kept as the ones set compares with.
 */
void
ex_options_init(
	struct vi_editor *editor)
{
	const char *lines;
	const char *shell;
	const char *directory;
	const char *terminal;
	long rows;

	/* The options that start on. */
	memset(&editor->options, 0, sizeof(editor->options));
	editor->options.autoprint = 1;
	editor->options.magic = 1;
	editor->options.mesg = 1;
	editor->options.prompt = 1;
	editor->options.remap = 1;
	editor->options.warn = 1;
	editor->options.wrapscan = 1;

	/* The numbers. */
	editor->options.report = 5;
	editor->options.shiftwidth = 8;
	editor->options.tabstop = 8;

	/* The window is one line less than the terminal, and a scroll is half of it. */
	rows = EX_DEFAULT_ROWS;
	lines = getenv("LINES");
	if (lines != NULL) {
		rows = strtol(lines, NULL, 10);
	}
	if (lines == NULL) {
		rows = ex_terminal_rows();
	}
	if (rows < 2) {
		rows = EX_DEFAULT_ROWS;
	}
	editor->options.window = rows - 1;
	editor->options.scroll = editor->options.window / 2;

	/* The shell is the user's, or the system's. */
	shell = getenv("SHELL");
	if (shell == NULL || shell[0] == '\0') {
		shell = "/bin/sh";
	}
	(void)snprintf(editor->options.shell, sizeof(editor->options.shell), "%s", shell);

	/* The directory of the recovery files is the temporary directory. */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0') {
		directory = "/var/tmp";
	}
	(void)snprintf(editor->options.directory, sizeof(editor->options.directory), "%s", directory);

	/* The text objects, the tag files and the terminal. */
	(void)snprintf(editor->options.paragraphs, sizeof(editor->options.paragraphs), "%s", "IPLPPPQPP LIpplpipbp");
	(void)snprintf(editor->options.sections, sizeof(editor->options.sections), "%s", "NHSHH HUnhsh");
	(void)snprintf(editor->options.tags, sizeof(editor->options.tags), "%s", "tags /usr/lib/tags");
	terminal = getenv("TERM");
	if (terminal == NULL) {
		terminal = "";
	}
	(void)snprintf(editor->options.term, sizeof(editor->options.term), "%s", terminal);

	/* These are the values set compares with, and the screen draws by. */
	editor->option_defaults = editor->options;
	vi_screen_configure(editor);
}

/*
 * Shows the file's name, whether it was changed, and where the cursor is.
 */
void
vi_ex_file_status(
	struct vi_editor *editor)
{
	const char *name;
	const char *modified;
	unsigned long line;
	unsigned long count;
	int modified_flag;

	/* A buffer without a file has no name to show. */
	name = editor->file_name;
	if (name == NULL) {
		name = "[No Name]";
	}

	/* A changed buffer says so. */
	modified = "";
	modified_flag = vi_undo_modified(editor);
	if (modified_flag) {
		modified = " [Modified]";
	}

	/* An empty buffer has no line to show. */
	count = (unsigned long)ex_line_count(editor);
	if (count == 0) {
		(void)snprintf(
			editor->message,
			sizeof(editor->message),
			"\"%s\"%s no lines in the buffer",
			name,
			modified);
		return;
	}

	/* Shows the line as one of the total and as a percentage. */
	line = (unsigned long)editor->cursor.line + 1;
	(void)snprintf(
		editor->message,
		sizeof(editor->message),
		"\"%s\"%s line %lu of %lu --%lu%%--",
		name,
		modified,
		line,
		count,
		line * 100 / count);
}

/*
 * Asks the terminal on the standard output how many rows it has.
 *
 * Returns 0 when it does not say (not a terminal, or no way to ask).
 */
static long
ex_terminal_rows(void)
{
#ifdef _WIN32
	/* Not asked here. */
	return 0;
#else
	struct winsize size;
	int status;

	/* Only a terminal has a size. */
	if (!isatty(STDOUT_FILENO)) {
		return 0;
	}

	/* Asks the kernel. */
	memset(&size, 0, sizeof(size));
	status = ioctl(STDOUT_FILENO, TIOCGWINSZ, &size);
	if (status != 0) {
		return 0;
	}

	/* The rows. */
	return (long)size.ws_row;
#endif
}
