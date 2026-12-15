/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The commands typed in command mode: movement, insertion, the d, c and y
 * operators, put, undo, repeat and the page keys.
 */

#include "userland/base/vi/vi.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <poll.h>
#endif

/*
 * The classes of character a word is made of.  A word is a run of one
 * class; blanks separate words, and an empty line counts as a word.
 */
enum char_class {
	CLASS_BLANK,
	CLASS_EMPTY,
	CLASS_WORD,
	CLASS_PUNCTUATION,
	CLASS_HIRAGANA,
	CLASS_KATAKANA,
	CLASS_IDEOGRAPH
};

/*
 * Where a movement ends and how an operator treats the text it crosses.
 *
 * A line-wise movement makes an operator act on whole lines.  An
 * inclusive one takes in the character at the end; an exclusive one
 * stops before it.  keep_column says that the movement went up or down
 * and the cursor should keep aiming at the column it had.  jump says that
 * the movement is one a later return to the place before it should undo.
 * has_range is set when an operator acts on the range from range_start to
 * range_end instead of the one between the cursor and the target.  key is
 * the key of the movement, as an operator read it.
 */
struct motion {
	struct vi_position target;
	int linewise;
	int inclusive;
	int keep_column;
	int jump;
	int has_range;
	struct vi_position range_start;
	struct vi_position range_end;
	int key;
};

static int read_count(struct vi_editor *editor, int key, unsigned long *count, int *has_count);
static int read_character(struct vi_editor *editor, int key, char *text, size_t *length);
static struct vi_line *line_at(struct vi_editor *editor, size_t index);
static size_t last_offset(const struct vi_line *line);
static size_t first_nonblank(const struct vi_line *line);
static enum char_class class_at(struct vi_editor *editor, struct vi_position position, int big);
static int step_forward(struct vi_editor *editor, struct vi_position *position);
static int step_backward(struct vi_editor *editor, struct vi_position *position);
static int position_before(struct vi_position first, struct vi_position second);
static int motion_word_forward(struct vi_editor *editor, unsigned long count, int big, int for_operator, struct motion *motion);
static void motion_buffer_end(struct vi_editor *editor, int for_operator, struct motion *motion);
static int motion_word_end(struct vi_editor *editor, unsigned long count, int big, struct motion *motion);
static int motion_word_backward(struct vi_editor *editor, unsigned long count, int big, struct motion *motion);
static int motion_find(struct vi_editor *editor, int key, unsigned long count, int repeat, struct motion *motion);
static int motion_search(struct vi_editor *editor, int key, unsigned long count, int for_operator, struct motion *motion);
static int motion_mark(struct vi_editor *editor, int key, int for_operator, struct motion *motion);
static int mark_range(struct vi_editor *editor, struct motion *motion);
static int motion_vertical(struct vi_editor *editor, size_t line, struct motion *motion);
static int motion_structure(struct vi_editor *editor, int key, unsigned long count, int for_operator, struct motion *motion);
static void motion_bar(struct vi_editor *editor, unsigned long count, struct motion *motion);
static int motion(struct vi_editor *editor, int key, unsigned long count, int has_count, int for_operator, struct motion *motion);
static int text_between(struct vi_editor *editor, struct vi_position start, struct vi_position end, int linewise, struct vi_register *copy);
static int operator_range(struct vi_editor *editor, int operator_key, unsigned long count, struct motion *moved, struct vi_position *start, struct vi_position *end, int *empty);
static int store_text(struct vi_editor *editor, struct vi_register *copy, int shift);
static int delete_lines(struct vi_editor *editor, size_t first, size_t last);
static int delete_between(struct vi_editor *editor, struct vi_position start, struct vi_position end);
static void operator(struct vi_editor *editor, int operator_key, unsigned long count);
static void insert_mode(struct vi_editor *editor, unsigned long count, int supplied);
static void insert_repeat(struct vi_editor *editor, unsigned long count);
static void insert_key(struct vi_editor *editor, int key);
static int insert_text(struct vi_editor *editor, const char *text, size_t length);
static void command_put(struct vi_editor *editor, int before, unsigned long count);
static void command_delete_characters(struct vi_editor *editor, unsigned long count, int backward);
static void command_replace(struct vi_editor *editor, unsigned long count);
static void command_join(struct vi_editor *editor, unsigned long count);
static void command_toggle_case(struct vi_editor *editor, unsigned long count);
static void command_ex_mode(struct vi_editor *editor);
static void command_undo(struct vi_editor *editor, unsigned long count, int forward);
static void command_redraw(struct vi_editor *editor);
static void command_execute(struct vi_editor *editor, unsigned long count, int has_count);
static void command_filter(struct vi_editor *editor, int key, unsigned long count);
static void command_shift(struct vi_editor *editor, int key, unsigned long count);
static void command_line_undo(struct vi_editor *editor);
static void command_alternate(struct vi_editor *editor);
static void command_run(struct vi_editor *editor, int key, size_t prefix);
static int buffer_name_valid(int name);
static void command_repeat(struct vi_editor *editor, unsigned long count, int has_count);
static void command_page(struct vi_editor *editor, int key, unsigned long count, int has_count);
static void command_scroll_line(struct vi_editor *editor, int key, unsigned long count);
static void command_z(struct vi_editor *editor, unsigned long count, int has_count);
static void command_mark(struct vi_editor *editor);
static int scroll_screen(struct vi_editor *editor, size_t line, int has_line, int key, size_t *cursor_line);
static void scroll_place(struct vi_editor *editor, size_t top);
static size_t scroll_top_for_bottom(struct vi_editor *editor, size_t last);
static void cursor_to_line(struct vi_editor *editor, size_t line);
static void show_output(struct vi_editor *editor);
static int wait_return(struct vi_editor *editor);
static void command_open(struct vi_editor *editor, int above);
static void command_line(struct vi_editor *editor);
static void command_ex_mode(struct vi_editor *editor);
static void record_key(struct vi_editor *editor, int key);
static int key_is_text(int key);
static void report_error(struct vi_editor *editor, int error);
static int key_ends_input(int key);
static int word_ends_at(struct vi_editor *editor, struct vi_position position, int big);
static int terminal_key(struct vi_editor *editor);
static int mapped_key(struct vi_editor *editor);
static int queue_add(struct vi_key_queue *queue, int key, unsigned char depth);
static int queue_add_front(struct vi_key_queue *queue, const char *keys, size_t count, unsigned char depth);
static void queue_drop(struct vi_key_queue *queue, size_t count);
static int is_word_key(int byte);
static void expand_abbreviation(struct vi_editor *editor);
static void insert_indent(struct vi_editor *editor, size_t line, size_t columns);
static void remove_supplied_indent(struct vi_editor *editor);
static int insert_control_d(struct vi_editor *editor);
static int insert_newline(struct vi_editor *editor);
static void show_match(struct vi_editor *editor, int closing);
static void wrap_line(struct vi_editor *editor);

/*
 * Runs one command, given its first key.
 *
 * The command reads any further keys it needs.  The main loop opens the
 * undo group before and closes it after.  A quote and a letter or a digit
 * before the command name the buffer the commands that use one take.
 */
void
vi_command(
	struct vi_editor *editor,
	int key)
{
	size_t prefix;
	int valid;
	int name;

	/* A buffer is named by a quote and a name; no other command uses it. */
	editor->register_name = 0;
	prefix = 0;
	if (key == '"') {
		name = vi_editor_key(editor);
		if (name == VI_KEY_STOP)
			return;

		/* Only some names are buffers. */
		valid = buffer_name_valid(name);
		if (!valid) {
			vi_bell(editor);
			return;
		}

		/* The command's own keys come next; the two keys of the name are not part of its count. */
		editor->register_name = name;
		prefix = 2;
		key = vi_editor_key(editor);
		if (key == VI_KEY_STOP) {
			editor->register_name = 0;
			return;
		}
	}

	/* Runs the command, then forgets the name. */
	command_run(editor, key, prefix);
	editor->register_name = 0;
}

/* Tells whether a key can name a buffer: a letter, or a digit from 1 to 9. */
static int
buffer_name_valid(
	int name)
{
	/* The letters a to z and A to Z and the digits 1 to 9 do; nothing else does. */
	return (name >= 'a' && name <= 'z') || (name >= 'A' && name <= 'Z') || (name >= '1' && name <= '9');
}

/*
 * Runs a command whose buffer name, if there was one, was read: prefix is
 * the number of keys the name took.
 */
static void
command_run(
	struct vi_editor *editor,
	int key,
	size_t prefix)
{
	struct motion moved;
	struct vi_line *line;
	unsigned long count;
	int has_count;
	int status;
	int next;

	/* Reads a count typed before the command. */
	key = read_count(editor, key, &count, &has_count);
	if (key == VI_KEY_STOP)
		return;

	/* Remembers which recorded keys were the count, so . can replace it. */
	editor->record.count_start = prefix;
	editor->record.count_end = prefix;
	if (has_count) {
		if (editor->record.length != 0)
			editor->record.count_end = editor->record.length - 1;
	}

	/* Chooses what the key does. */
	switch (key) {
	case 'i':
		editor->insert_label = "-- INSERT --";
		insert_mode(editor, count, 0);
		break;
	case 'a':
		/* Appends after the character under the cursor. */
		line = line_at(editor, editor->cursor.line);
		editor->cursor.offset = vi_text_next(line->text, line->length, editor->cursor.offset);
		editor->insert_label = "-- APPEND --";
		insert_mode(editor, count, 0);
		break;
	case 'I':
		editor->cursor.offset = first_nonblank(line_at(editor, editor->cursor.line));
		editor->insert_label = "-- INSERT --";
		insert_mode(editor, count, 0);
		break;
	case 'A':
		editor->cursor.offset = line_at(editor, editor->cursor.line)->length;
		editor->insert_label = "-- APPEND --";
		insert_mode(editor, count, 0);
		break;
	case 'o':
		command_open(editor, 0);
		break;
	case 'O':
		command_open(editor, 1);
		break;
	case 'd':
	case 'c':
	case 'y':
		operator(editor, key, count);
		break;
	case 'D':
		editor->pending_key = '$';
		operator(editor, 'd', count);
		break;
	case 'C':
		editor->pending_key = '$';
		operator(editor, 'c', count);
		break;
	case 's':
		editor->pending_key = 'l';
		operator(editor, 'c', count);
		break;
	case 'S':
		editor->pending_key = 'c';
		operator(editor, 'c', count);
		break;
	case 'Y':
		editor->pending_key = 'y';
		operator(editor, 'y', count);
		break;
	case 'x':
	case VI_KEY_DELETE:
		command_delete_characters(editor, count, 0);
		break;
	case 'X':
		command_delete_characters(editor, count, 1);
		break;
	case 'r':
		command_replace(editor, count);
		break;
	case 'J':
		command_join(editor, count);
		break;
	case '~':
		command_toggle_case(editor, count);
		break;
	case 'p':
		command_put(editor, 0, count);
		break;
	case 'P':
		command_put(editor, 1, count);
		break;
	case 'u':
		/* u takes back the last change, and takes the undo back when typed again; multiundo goes further back. */
		if (editor->options.multiundo)
			command_undo(editor, count, 0);
		else
			vi_ex_command(editor, "undo");

		break;
	case VI_KEY_CONTROL_R:
		/* CONTROL-R draws the screen again; multiundo makes the undone change again. */
		if (editor->options.multiundo)
			command_undo(editor, count, 1);
		else
			command_redraw(editor);

		break;
	case '@':
		command_execute(editor, count, has_count);
		break;
	case '&':
		vi_ex_command(editor, "&");
		break;
	case '!':
		command_filter(editor, key, count);
		break;
	case '<':
	case '>':
		command_shift(editor, key, count);
		break;
	case 'U':
		command_line_undo(editor);
		break;
	case VI_KEY_CONTROL_CARET:
		command_alternate(editor);
		break;
	case VI_KEY_CONTROL_RBRACKET:
		/* Tags are not supported yet; the ex command says so as well. */
		vi_message(editor, "Tags are not supported");
		vi_bell(editor);
		break;
	case '.':
		command_repeat(editor, count, has_count);
		break;
	case ':':
		command_line(editor);
		break;
	case 'Q':
		command_ex_mode(editor);
		break;
	case 'Z':
		/* ZZ writes and quits; ZQ quits without writing. */
		next = vi_editor_key(editor);
		if (next == 'Z')
			vi_ex_command(editor, "x");
		else if (next == 'Q')
			vi_ex_command(editor, "q!");
		else
			vi_bell(editor);
		break;
	case VI_KEY_CONTROL_F:
	case VI_KEY_CONTROL_B:
	case VI_KEY_CONTROL_D:
	case VI_KEY_CONTROL_U:
	case VI_KEY_PAGE_UP:
	case VI_KEY_PAGE_DOWN:
		command_page(editor, key, count, has_count);
		break;
	case VI_KEY_CONTROL_E:
	case VI_KEY_CONTROL_Y:
		command_scroll_line(editor, key, count);
		break;
	case 'z':
		command_z(editor, count, has_count);
		break;
	case 'm':
		command_mark(editor);
		break;
	case VI_KEY_CONTROL_L:
		command_redraw(editor);
		break;
	case VI_KEY_CONTROL_G:
		vi_ex_file_status(editor);
		break;
	case VI_KEY_CONTROL_Z:
		vi_suspend(editor);
		break;
	case VI_KEY_ESCAPE:
	case VI_KEY_CONTROL_C:
		/* Nothing is pending in command mode, so the key only rings. */
		vi_bell(editor);
		break;
	case VI_KEY_STOP:
		break;
	default:
		/* Any other key is a movement or an unknown key. */
		status = motion(editor, key, count, has_count, 0, &moved);
		if (status != 0) {
			vi_bell(editor);
			break;
		}

		/* A movement that goes far leaves the place it started from as the previous context. */
		if (moved.jump == 1)
			vi_context_save(editor);
		else if (moved.jump == 2 && moved.target.line != editor->cursor.line)
			vi_context_save(editor);
		else if (moved.jump == 3 && (moved.target.line != editor->cursor.line || moved.target.offset != editor->cursor.offset))
			vi_context_save(editor);

		/* Moves the cursor. */
		editor->cursor = moved.target;
		vi_cursor_clamp(editor);

		/* j and k keep aiming at the remembered column; $ aims at every line's end. */
		if (moved.keep_column)
			return;
		line = line_at(editor, editor->cursor.line);
		editor->want_column = vi_text_column(line->text, line->length, editor->cursor.offset);
		if (key == '$' || key == VI_KEY_END)
			editor->want_column = SIZE_MAX;
		return;
	}

	/* Every command but a movement leaves the cursor on a character, aiming at its column. */
	vi_cursor_clamp(editor);
	line = line_at(editor, editor->cursor.line);
	editor->want_column = vi_text_column(line->text, line->length, editor->cursor.offset);
}

/*
 * Keeps the keys of a command that changed the buffer for the . command.
 *
 * Called by the main loop after each command.
 */
void
vi_command_finish(
	struct vi_editor *editor)
{
	/* Recording ends with the command. */
	editor->recording = 0;

	/* A command that changed nothing, or had too many keys, leaves the last change as it was. */
	if (!editor->changed)
		return;
	if (editor->record.overflow)
		return;

	/* The command's keys become the change . repeats. */
	editor->repeat = editor->record;
}

/*
 * Reads the next key for a command.
 *
 * Keys fed back by the . command come first, then those an @ command left.  Otherwise the screen is
 * brought up to date, unless more keys are already waiting, and a key is
 * read from the terminal, with signals handled while waiting.  Returns
 * VI_KEY_STOP when the editor must stop.
 */
int
vi_editor_key(
	struct vi_editor *editor)
{
	int key;

	/* A stopping editor reads no more keys. */
	if (editor->quit)
		return VI_KEY_STOP;

	/* A key put back by the command itself comes first. */
	if (editor->pending_key != 0) {
		key = editor->pending_key;
		editor->pending_key = 0;
		return key;
	}

	/* Keys fed back by the . command come next, and are recorded like typed ones. */
	if (editor->replay.position < editor->replay.length) {
		key = editor->replay.keys[editor->replay.position];
		editor->replay.position++;
		record_key(editor, key);
		return key;
	}

	/* Keys that an @ command left come next, and are recorded like typed ones. */
	key = vi_execute_key(editor);
	if (key >= 0) {
		record_key(editor, key);
		return key;
	}

	/* A key of the terminal, or of a map that the keys typed made. */
	key = mapped_key(editor);
	if (key == VI_KEY_STOP)
		return key;

	/* Records the key for the . command. */
	record_key(editor, key);

	/* Succeeded: the key. */
	return key;
}

/*
 * Waits for a key from the terminal.
 *
 * The screen is brought up to date unless more keys are already waiting,
 * and signals are handled while waiting.  Returns the key, or VI_KEY_STOP
 * when the editor must stop.
 */
static int
terminal_key(
	struct vi_editor *editor)
{
	int key;
	int pending;
	int stop;

	/* Waits for a key from the terminal. */
	for (;;) {
		/* Handles the signals that arrived since the last wait, stopping if one asks to. */
		stop = vi_signal_pending(editor);
		if (stop)
			return VI_KEY_STOP;

		/* Draws the screen unless pasted or typed-ahead keys are waiting. */
		pending = vi_terminal_input_pending(&editor->terminal);
		if (!pending)
			vi_screen_update(editor);

		/* Reads a key from the terminal. */
		key = vi_terminal_read_key(&editor->terminal);
		if (key == VI_KEY_STOP) {
			/* The terminal went away; the editor stops. */
			editor->quit = 1;
			editor->exit_status = 1;
			return VI_KEY_STOP;
		}

		/* A key ends the wait. */
		if (key >= 0)
			break;

		/* A signal ended the wait; the next turn handles it. */
	}

	/* Succeeded: the key. */
	return key;
}

/*
 * Gives the next key through the maps.
 *
 * Keys a map made that are not to be mapped again come first.  The keys
 * typed are matched against the maps of the mode (map in command mode,
 * map! in input mode): while they are the start of a longer map the
 * editor waits for another key; when they are a whole map the keys of its
 * right side take their place, and with the remap option they are matched
 * again.  Keys that start no map go out as typed.
 */
static int
mapped_key(
	struct vi_editor *editor)
{
	struct vi_key_queue *input;
	struct vi_key_queue *output;
	const struct ex_map *entry;
	size_t length;
	size_t match;
	size_t match_length;
	size_t found;
	size_t index;
	size_t count;
	unsigned char depth;
	int use_maps;
	int input_mode;
	int exact;
	int longer;
	int need_more;
	int key;
	int status;

	input = &editor->map_input;
	output = &editor->map_output;
	for (;;) {
		/* Keys a map made, not to be mapped again, are handed out as they are. */
		if (output->length > 0) {
			key = output->keys[0];
			queue_drop(output, 1);
			return key;
		}

		/* Maps work in command mode and in input mode, not on a typed : line or while a question is answered. */
		use_maps = 0;
		if (!editor->map_disabled && editor->map_count > 0) {
			if (editor->mode == VI_MODE_COMMAND || editor->mode == VI_MODE_INSERT)
				use_maps = 1;
		}

		if (!use_maps) {
			/* Keys that wait are handed out as they are. */
			if (input->length > 0) {
				key = input->keys[0];
				queue_drop(input, 1);
				return key;
			}

			return terminal_key(editor);
		}

		/* Waits for a key when none is waiting to be matched. */
		if (input->length == 0) {
			key = terminal_key(editor);
			if (key == VI_KEY_STOP)
				return key;
			status = queue_add(input, key, 0);
			if (status != 0)
				return key;
		}

		/* Looks at the keys one more at a time, to find the longest map the keys start with. */
		input_mode = editor->mode == VI_MODE_INSERT;
		length = input->length;
		found = 0;
		match_length = 0;
		need_more = 0;
		for (count = 1; count <= length; count++) {
			exact = ex_map_lookup(editor, input->keys, count, input_mode, &match, &longer);
			if (exact) {
				found = match;
				match_length = count;
			}

			/* Nothing longer can match; stop looking. */
			if (!longer)
				break;

			/* A longer map may match if more keys come. */
			if (count == length)
				need_more = 1;
		}

		/* The keys are the start of a longer map: waits for one more. */
		if (need_more) {
			key = terminal_key(editor);
			if (key == VI_KEY_STOP)
				return key;
			status = queue_add(input, key, 0);
			if (status != 0)
				return key;
			continue;
		}

		/* The keys start no map: the first goes out as typed. */
		if (found == 0) {
			key = input->keys[0];
			queue_drop(input, 1);
			return key;
		}

		/* A map: its keys are replaced by the right side. */
		entry = &editor->maps[found - 1];
		depth = 0;
		for (index = 0; index < match_length; index++) {
			if (input->depth[index] > depth)
				depth = input->depth[index];
		}

		/* Maps that map each other without end are stopped. */
		if ((size_t)depth + 1 > EX_MAP_DEPTH_LIMIT) {
			input->length = 0;
			output->length = 0;
			vi_message(editor, "Map loop");
			vi_bell(editor);
			continue;
		}

		queue_drop(input, match_length);
		depth++;
		if (editor->options.remap) {
			status = queue_add_front(input, entry->rhs, entry->rhs_length, depth);
		} else {
			status = 0;
			for (index = 0; status == 0 && index < entry->rhs_length; index++)
				status = queue_add(output, (int)(unsigned char)entry->rhs[index], depth);
		}

		if (status != 0) {
			input->length = 0;
			output->length = 0;
			vi_message(editor, "Map expansion too long");
			vi_bell(editor);
		}
	}
}

/* Adds a key at the end of a queue. Returns 0, or -1 when the queue is full. */
static int
queue_add(
	struct vi_key_queue *queue,
	int key,
	unsigned char depth)
{
	/* A full queue refuses the key. */
	if (queue->length >= VI_MAP_QUEUE_LENGTH)
		return -1;

	/* Adds it. */
	queue->keys[queue->length] = key;
	queue->depth[queue->length] = depth;
	queue->length++;

	/* Succeeded. */
	return 0;
}

/* Adds the bytes of a text as keys at the front of a queue. Returns 0, or -1 when they do not fit. */
static int
queue_add_front(
	struct vi_key_queue *queue,
	const char *keys,
	size_t count,
	unsigned char depth)
{
	size_t index;

	/* Everything must fit. */
	if (queue->length + count > VI_MAP_QUEUE_LENGTH)
		return -1;

	/* Moves the waiting keys up to make room. */
	memmove(queue->keys + count, queue->keys, queue->length * sizeof(queue->keys[0]));
	memmove(queue->depth + count, queue->depth, queue->length);

	/* Puts the new keys in front. */
	for (index = 0; index < count; index++) {
		queue->keys[index] = (int)(unsigned char)keys[index];
		queue->depth[index] = depth;
	}

	queue->length += count;

	/* Succeeded. */
	return 0;
}

/* Takes keys off the front of a queue. */
static void
queue_drop(
	struct vi_key_queue *queue,
	size_t count)
{
	/* Takes no more than there are. */
	if (count > queue->length)
		count = queue->length;

	/* Moves the rest down. */
	memmove(queue->keys, queue->keys + count, (queue->length - count) * sizeof(queue->keys[0]));
	memmove(queue->depth, queue->depth + count, queue->length - count);
	queue->length -= count;
}

/*
 * Sets the message shown on the bottom line until the next key.
 */
void
vi_message(
	struct vi_editor *editor,
	const char *text)
{
	/* Copies the message, cut to the room there is. */
	(void)snprintf(editor->message, sizeof(editor->message), "%s", text);
}

/*
 * Rings the terminal's bell for a key that could not be done.
 */
void
vi_bell(
	struct vi_editor *editor)
{
	/* The bell goes out with the next screen update. */
	vi_terminal_command(&editor->terminal, editor->terminal.bell_string);

	/* An error ends what an @ command still had to run. */
	vi_execute_drop(editor);
}

/*
 * Keeps the cursor on the buffer: on an existing line and, in command
 * mode, on the start of a character of the line.
 */
void
vi_cursor_clamp(
	struct vi_editor *editor)
{
	struct vi_line *line;
	size_t last;
	size_t next;
	size_t start;

	/* The cursor's line must exist. */
	if (editor->cursor.line >= editor->buffer.count)
		editor->cursor.line = editor->buffer.count - 1;

	/* Finds the cursor's line. */
	line = line_at(editor, editor->cursor.line);

	/* Insert mode may rest at the end of the line; command mode rests on the last character. */
	if (editor->mode == VI_MODE_INSERT) {
		if (editor->cursor.offset > line->length)
			editor->cursor.offset = line->length;
	} else {
		last = last_offset(line);
		if (editor->cursor.offset > last)
			editor->cursor.offset = last;
	}

	/* The cursor must sit on the first byte of a character: the start of the one that ends after it. */
	if (editor->cursor.offset < line->length) {
		next = vi_text_next(line->text, line->length, editor->cursor.offset);
		start = vi_text_previous(line->text, line->length, next);
		editor->cursor.offset = start;
	}
}

/*
 * Moves the cursor to the first character of its line that is not blank.
 */
void
vi_cursor_first_nonblank(
	struct vi_editor *editor)
{
	/* Finds the first character after the leading blanks. */
	editor->cursor.offset = first_nonblank(line_at(editor, editor->cursor.line));
}

/*
 * Reads a line typed on the bottom row after a : or a /.
 *
 * Returns 1 when RETURN ends the line, or 0 when ESC, CONTROL-C or erasing
 * past the start abandons it.  The line is left in the editor's input.
 */
int
vi_read_line(
	struct vi_editor *editor,
	char prompt)
{
	enum vi_mode previous;
	char text[8];
	size_t length;
	size_t start;
	int key;
	int result;
	int abandon;
	int typed;

	/* Shows the prompt with an empty line after it. */
	previous = editor->mode;
	editor->mode = VI_MODE_LINE;
	editor->input_prompt = prompt;
	editor->input_length = 0;
	editor->input[0] = '\0';

	/* Takes keys until the line is ended or abandoned. */
	result = 0;
	for (;;) {
		key = vi_editor_key(editor);

		/* RETURN ends the line; ESC and CONTROL-C abandon it, as does a stopping editor. */
		if (key == VI_KEY_RETURN || key == VI_KEY_NEWLINE) {
			result = 1;
			break;
		}

		/* ESC, CONTROL-C and a stopping editor abandon the line. */
		abandon = key_ends_input(key);
		if (abandon)
			break;

		/* Erasing removes one character; erasing an empty line abandons it. */
		if (key == VI_KEY_BACKSPACE || key == VI_KEY_ERASE) {
			if (editor->input_length == 0)
				break;
			start = vi_text_previous(editor->input, editor->input_length, editor->input_length);
			editor->input_length = start;
			editor->input[start] = '\0';
			continue;
		}

		/* CONTROL-U empties the line. */
		if (key == VI_KEY_CONTROL_U) {
			editor->input_length = 0;
			editor->input[0] = '\0';
			continue;
		}

		/* Keys without a character of their own are refused. */
		typed = key_is_text(key);
		if (!typed) {
			vi_bell(editor);
			continue;
		}

		/* Adds the character, whole, if it fits. */
		result = read_character(editor, key, text, &length);
		if (result != 0) {
			result = 0;
			continue;
		}

		/* Refuses a character that does not fit. */
		if (editor->input_length + length >= sizeof(editor->input)) {
			vi_bell(editor);
			continue;
		}

		/* Adds the character to the line. */
		memcpy(editor->input + editor->input_length, text, length);
		editor->input_length += length;
		editor->input[editor->input_length] = '\0';
	}

	/* Goes back to the mode the line was typed from. */
	editor->mode = previous;

	/* Succeeded: whether the line was ended rather than abandoned. */
	return result;
}

/* Reads the digits of a count and returns the first key after them. */
static int
read_count(
	struct vi_editor *editor,
	int key,
	unsigned long *count,
	int *has_count)
{
	unsigned long value;

	/* A command without a count acts once. */
	*count = 1;
	*has_count = 0;
	value = 0;

	/* Takes digits; a 0 that starts the number is the 0 command instead. */
	for (;;) {
		if (key < '0' || key > '9')
			break;
		if (key == '0' && !*has_count)
			break;

		/* Adds the digit, holding the count at its limit. */
		value = value * 10 + (unsigned long)(key - '0');
		if (value > VI_COUNT_LIMIT)
			value = VI_COUNT_LIMIT;
		*has_count = 1;
		key = vi_editor_key(editor);
	}

	/* A count of zero is not possible here, since the first digit is never 0. */
	if (*has_count)
		*count = value;

	/* Succeeded: the key after the count. */
	return key;
}

/*
 * Reads a whole UTF-8 character that starts with the given key, taking
 * its following bytes from the next keys.  A key that is not a following
 * byte ends the character early and is put back.  Returns 0 with the
 * character, or -1 when the key has no character (ESC, a special key).
 */
static int
read_character(
	struct vi_editor *editor,
	int key,
	char *text,
	size_t *length)
{
	size_t needed;
	int next;

	/* Keys without a byte of their own, and ESC, have no character. */
	if (key > 0xff)
		return -1;
	if (key == VI_KEY_ESCAPE)
		return -1;

	/* The first byte tells how many bytes the character has. */
	needed = 1;
	if (key >= 0xf0 && key < 0xf5)
		needed = 4;
	else if (key >= 0xe0 && key < 0xf0)
		needed = 3;
	else if (key >= 0xc2 && key < 0xe0)
		needed = 2;

	/* Takes the following bytes. */
	text[0] = (char)key;
	*length = 1;
	while (*length < needed) {
		next = vi_editor_key(editor);
		if (next < 0x80 || next > 0xbf) {
			/* Not a following byte: the character ends here and the key is read again. */
			if (next != VI_KEY_STOP)
				editor->pending_key = next;
			break;
		}

		/* Takes the following byte into the character. */
		text[*length] = (char)next;
		(*length)++;
	}

	/* Succeeded: the bytes of the character. */
	return 0;
}

/* Gives the line at an index of the buffer. */
static struct vi_line *
line_at(
	struct vi_editor *editor,
	size_t index)
{
	/* The table holds the lines in order. */
	return &editor->buffer.lines[index];
}

/* Gives the offset of the last character of a line, or 0 for an empty line. */
static size_t
last_offset(
	const struct vi_line *line)
{
	size_t offset;

	/* An empty line has its cursor at 0. */
	if (line->length == 0)
		return 0;

	/* Steps back from the end over one character. */
	offset = vi_text_previous(line->text, line->length, line->length);

	/* Succeeded: the start of the last character. */
	return offset;
}

/* Gives the offset of the first character of a line that is not a space or a tab. */
static size_t
first_nonblank(
	const struct vi_line *line)
{
	size_t offset;

	/* Skips the leading spaces and tabs. */
	offset = 0;
	while (offset < line->length) {
		if (line->text[offset] != ' ' && line->text[offset] != '\t')
			break;
		offset++;
	}

	/* A line of blanks keeps the cursor on its last character. */
	if (offset == line->length)
		offset = last_offset(line);

	/* Succeeded: the offset. */
	return offset;
}

/*
 * Gives the class of the character at a position for the word movements.
 *
 * The end of a line reads as a blank (the newline), and an empty line has
 * its own class.  With big set, every character that is not blank is of
 * one class.
 */
static enum char_class
class_at(
	struct vi_editor *editor,
	struct vi_position position,
	int big)
{
	struct vi_line *line;
	unsigned long code;

	/* Finds the line of the position. */
	line = line_at(editor, position.line);

	/* An empty line, and the newline at the end of a line. */
	if (line->length == 0)
		return CLASS_EMPTY;
	if (position.offset >= line->length)
		return CLASS_BLANK;

	/* Spaces, tabs and the ideographic space are blanks. */
	code = vi_text_code(line->text, line->length, position.offset);
	if (code == ' ')
		return CLASS_BLANK;
	if (code == '\t')
		return CLASS_BLANK;
	if (code == 0x3000)
		return CLASS_BLANK;

	/* A big word is any run of characters that are not blank. */
	if (big)
		return CLASS_WORD;

	/* ASCII splits into letters, digits and underscore against punctuation. */
	if (code < 0x80) {
		if (code == '_')
			return CLASS_WORD;
		if (code >= '0' && code <= '9')
			return CLASS_WORD;
		if (code >= 'a' && code <= 'z')
			return CLASS_WORD;
		if (code >= 'A' && code <= 'Z')
			return CLASS_WORD;
		return CLASS_PUNCTUATION;
	}

	/* Japanese splits by script, so a w steps from kana to kanji. */
	if (code >= 0x3001 && code <= 0x303f)
		return CLASS_PUNCTUATION;
	if (code >= 0x3040 && code <= 0x309f)
		return CLASS_HIRAGANA;
	if (code >= 0x30a0 && code <= 0x30ff)
		return CLASS_KATAKANA;
	if (code >= 0x3400 && code <= 0x4dbf)
		return CLASS_IDEOGRAPH;
	if (code >= 0x4e00 && code <= 0x9fff)
		return CLASS_IDEOGRAPH;
	if (code >= 0xf900 && code <= 0xfaff)
		return CLASS_IDEOGRAPH;
	if (code >= 0x20000 && code <= 0x3ffff)
		return CLASS_IDEOGRAPH;
	if (code >= 0xff01 && code <= 0xff0f)
		return CLASS_PUNCTUATION;
	if (code >= 0xff1a && code <= 0xff20)
		return CLASS_PUNCTUATION;

	/* Any other character, invalid bytes included, is part of a word. */
	return CLASS_WORD;
}

/*
 * Moves a position one character forward, through the newline at the end
 * of each line.  Returns 0, or -1 at the end of the buffer.
 */
static int
step_forward(
	struct vi_editor *editor,
	struct vi_position *position)
{
	struct vi_line *line;

	/* Finds the line of the position. */
	line = line_at(editor, position->line);

	/* Within the line, steps over one character, onto the newline at the end. */
	if (position->offset < line->length) {
		position->offset = vi_text_next(line->text, line->length, position->offset);
		return 0;
	}

	/* From the newline, goes to the start of the next line. */
	if (position->line + 1 >= editor->buffer.count)
		return -1;

	/* Moves to the start of the next line. */
	position->line++;
	position->offset = 0;

	/* Succeeded. */
	return 0;
}

/*
 * Moves a position one character back, onto the newline of the previous
 * line from the start of a line.  Returns 0, or -1 at the start of the
 * buffer.
 */
static int
step_backward(
	struct vi_editor *editor,
	struct vi_position *position)
{
	struct vi_line *line;

	/* Within the line, steps back over one character. */
	if (position->offset > 0) {
		line = line_at(editor, position->line);
		position->offset = vi_text_previous(line->text, line->length, position->offset);
		return 0;
	}

	/* From the start of a line, goes to the newline of the line before. */
	if (position->line == 0)
		return -1;

	/* Moves to the end of the line before. */
	position->line--;
	position->offset = line_at(editor, position->line)->length;

	/* Succeeded. */
	return 0;
}

/* Tells whether one position comes before another in the buffer. */
static int
position_before(
	struct vi_position first,
	struct vi_position second)
{
	/* The line decides, and on the same line the offset. */
	if (first.line < second.line)
		return 1;
	if (first.line > second.line)
		return 0;
	if (first.offset < second.offset)
		return 1;

	/* Not before: the same place or after. */
	return 0;
}

/*
 * Moves to the start of the next word, count times.
 *
 * An operator does not reach into the next line: dw on the last word of a
 * line stops at the end of the line, as in every vi.
 */
static int
motion_word_forward(
	struct vi_editor *editor,
	unsigned long count,
	int big,
	int for_operator,
	struct motion *motion)
{
	struct vi_position position;
	enum char_class start_class;
	enum char_class class;
	struct vi_line *line;
	int status;

	/* Starts from the cursor. */
	position = editor->cursor;

	/* Steps over one word and the blanks after it, count times. */
	while (count > 0) {
		count--;

		/* Leaves the word under the cursor, or the empty line. */
		start_class = class_at(editor, position, big);
		if (start_class == CLASS_EMPTY) {
			status = step_forward(editor, &position);
			if (status != 0) {
				motion_buffer_end(editor, for_operator, motion);
				return 0;
			}
		} else if (start_class != CLASS_BLANK) {
			for (;;) {
				line = line_at(editor, position.line);
				if (position.offset >= line->length)
					break;
				class = class_at(editor, position, big);
				if (class != start_class)
					break;
				status = step_forward(editor, &position);
				if (status != 0) {
					motion_buffer_end(editor, for_operator, motion);
					return 0;
				}
			}
		}

		/* An operator's last word stops at the end of its line. */
		if (for_operator && count == 0) {
			line = line_at(editor, position.line);
			if (position.line == editor->cursor.line && position.offset >= line->length) {
				motion->target = position;
				return 0;
			}
		}

		/* Skips blanks and newlines, stopping at an empty line. */
		for (;;) {
			class = class_at(editor, position, big);
			if (class != CLASS_BLANK)
				break;
			status = step_forward(editor, &position);
			if (status != 0) {
				motion_buffer_end(editor, for_operator, motion);
				return 0;
			}
		}
	}

	/* An operator that crossed into a later line acts up to the end of the first. */
	if (for_operator && position.line != editor->cursor.line) {
		position.line = editor->cursor.line;
		position.offset = line_at(editor, position.line)->length;
	}

	/* Tells where the movement ends. */
	motion->target = position;

	/* Succeeded. */
	return 0;
}

/*
 * Ends a forward word movement that ran off the end of the buffer: on the
 * last character, or past it for an operator, so dw takes the last word.
 */
static void
motion_buffer_end(
	struct vi_editor *editor,
	int for_operator,
	struct motion *motion)
{
	struct vi_line *line;

	/* The last line of the buffer. */
	motion->target.line = editor->buffer.count - 1;
	line = line_at(editor, motion->target.line);

	/* Its last character, or its end for an operator. */
	motion->target.offset = last_offset(line);
	if (for_operator)
		motion->target.offset = line->length;
}

/* Moves to the end of the word, or of the next word, count times. */
static int
motion_word_end(
	struct vi_editor *editor,
	unsigned long count,
	int big,
	struct motion *motion)
{
	struct vi_position position;
	struct vi_position next;
	enum char_class class;
	enum char_class next_class;
	int status;

	/* Starts from the cursor. */
	position = editor->cursor;

	/* Moves one character, skips blanks, then runs to the end of the word, count times. */
	while (count > 0) {
		count--;

		/* Always moves at least one character. */
		status = step_forward(editor, &position);
		if (status != 0)
			return -1;

		/* Skips blanks, newlines and empty lines. */
		for (;;) {
			class = class_at(editor, position, big);
			if (class != CLASS_BLANK && class != CLASS_EMPTY)
				break;
			status = step_forward(editor, &position);
			if (status != 0)
				return -1;
		}

		/* Runs to the last character of the same class on the line. */
		for (;;) {
			next = position;
			status = step_forward(editor, &next);
			if (status != 0)
				break;
			if (next.line != position.line)
				break;
			next_class = class_at(editor, next, big);
			if (next_class != class)
				break;
			position = next;
		}
	}

	/* Ends on the last character of the word, which the movement takes in. */
	motion->target = position;
	motion->inclusive = 1;

	/* Succeeded. */
	return 0;
}

/* Moves to the start of the word, or of the previous word, count times. */
static int
motion_word_backward(
	struct vi_editor *editor,
	unsigned long count,
	int big,
	struct motion *motion)
{
	struct vi_position position;
	struct vi_position previous;
	enum char_class class;
	enum char_class previous_class;
	int status;

	/* Starts from the cursor. */
	position = editor->cursor;

	/* Moves one character, skips blanks back, then runs to the start of the word, count times. */
	while (count > 0) {
		count--;

		/* Always moves at least one character. */
		status = step_backward(editor, &position);
		if (status != 0)
			return -1;

		/* Skips blanks and newlines back, stopping at an empty line. */
		for (;;) {
			class = class_at(editor, position, big);
			if (class != CLASS_BLANK)
				break;
			status = step_backward(editor, &position);
			if (status != 0) {
				position.line = 0;
				position.offset = 0;
				motion->target = position;
				return 0;
			}
		}

		/* An empty line is a word of its own. */
		if (class == CLASS_EMPTY)
			continue;

		/* Runs back to the first character of the same class on the line. */
		while (position.offset > 0) {
			previous = position;
			(void)step_backward(editor, &previous);
			previous_class = class_at(editor, previous, big);
			if (previous_class != class)
				break;
			position = previous;
		}
	}

	/* Tells where the movement ends. */
	motion->target = position;

	/* Succeeded. */
	return 0;
}

/*
 * Moves to a character on the line with f, F, t or T, or repeats the last
 * such movement with ; or ,.
 */
static int
motion_find(
	struct vi_editor *editor,
	int key,
	unsigned long count,
	int repeat,
	struct motion *motion)
{
	struct vi_line *line;
	size_t offset;
	size_t found;
	int forward;
	int before;
	int status;
	int compare;
	int typed;

	/* Finds the cursor's line. */
	line = line_at(editor, editor->cursor.line);

	/* A new search reads the character to look for. */
	if (!repeat) {
		typed = vi_editor_key(editor);
		status = read_character(editor, typed, editor->find_text, &editor->find_length);
		if (status != 0)
			return -1;
		editor->find_key = key;
	} else if (editor->find_key == 0) {
		return -1;
	}

	/* f and t look forward; F and T look back.  , turns the direction around. */
	key = editor->find_key;
	forward = 0;
	if (key == 'f' || key == 't')
		forward = 1;
	if (repeat == ',') {
		if (forward)
			forward = 0;
		else
			forward = 1;
	}

	/* t and T stop beside the character instead of on it. */
	before = 0;
	if (key == 't' || key == 'T')
		before = 1;

	/* Finds the character count times, stepping past the one beside a repeated t. */
	offset = editor->cursor.offset;
	found = offset;
	if (repeat && before) {
		if (forward)
			offset = vi_text_next(line->text, line->length, offset);
		else
			offset = vi_text_previous(line->text, line->length, offset);
	}
	while (count > 0) {
		/* Steps one character in the direction of the search. */
		if (forward) {
			offset = vi_text_next(line->text, line->length, offset);
			if (offset >= line->length)
				return -1;
		} else {
			if (offset == 0)
				return -1;
			offset = vi_text_previous(line->text, line->length, offset);
		}

		/* Counts a match when the character there is the one looked for. */
		if (line->length - offset < editor->find_length)
			continue;
		compare = memcmp(line->text + offset, editor->find_text, editor->find_length);
		if (compare == 0) {
			found = offset;
			count--;
		}
	}

	/* t and T stop beside the character. */
	if (before) {
		if (forward)
			found = vi_text_previous(line->text, line->length, found);
		else
			found = vi_text_next(line->text, line->length, found);
	}

	/* Tells where the movement ends; f and t take in the character they stop on. */
	motion->target.line = editor->cursor.line;
	motion->target.offset = found;
	if (forward)
		motion->inclusive = 1;

	/* Succeeded. */
	return 0;
}

/*
 * Moves to a match of a pattern with /, ?, n or N.
 *
 * A search typed with a closing delimiter moves by lines, from the line of
 * the match by the offset that follows, or runs a z command on that line.
 * n and N use the offset of the last search.
 */
static int
motion_search(
	struct vi_editor *editor,
	int key,
	unsigned long count,
	int for_operator,
	struct motion *motion)
{
	struct vi_search_offset offset;
	struct vi_position position;
	struct vi_line *line;
	char pattern[VI_INPUT_LENGTH];
	size_t target_line;
	size_t cursor_line;
	size_t amount;
	int backward;
	int accepted;
	int status;

	/* / and ? read a new pattern and the offset after it; an empty pattern reuses the last. */
	if (key == '/' || key == '?') {
		backward = 0;
		if (key == '?')
			backward = 1;
		accepted = vi_read_line(editor, (char)key);
		if (!accepted)
			return -2;
		status = vi_search_parse(editor->input, key, pattern, sizeof(pattern), &offset);
		if (status != 0) {
			vi_message(editor, "Bad search pattern or offset");
			return -2;
		}

		status = vi_search_set(editor, pattern, backward);
		if (status != 0)
			return -2;
		editor->search_offset = offset;
	} else if (editor->last_pattern == NULL) {
		vi_message(editor, "No previous pattern");
		return -2;
	}

	/* n searches the way the pattern was typed; N the other way. */
	backward = editor->search_backward;
	if (key == 'N') {
		if (backward)
			backward = 0;
		else
			backward = 1;
	}

	/* Finds the match count times. */
	position = editor->cursor;
	while (count > 0) {
		status = vi_search_find(editor, position, backward, &position);
		if (status != 0)
			return -2;
		count--;
	}

	/* Without an offset the movement ends on the match, by characters. */
	offset = editor->search_offset;
	motion->jump = 3;
	if (!offset.present) {
		motion->target = position;
		return 0;
	}

	/* A z command shows the line of the match and puts the cursor on it; an operator cannot act on that. */
	if (offset.z) {
		if (for_operator)
			return -1;
		if (offset.z_has_window && offset.z_window > 0)
			editor->options.window = (long)offset.z_window;
		key = VI_KEY_RETURN;
		if (offset.z_key != 0)
			key = offset.z_key;
		status = scroll_screen(editor, position.line, 1, key, &cursor_line);
		if (status != 0)
			return -1;
		motion->target.line = cursor_line;
		motion->target.offset = first_nonblank(line_at(editor, cursor_line));
		motion->linewise = 1;
		return 0;
	}

	/* The movement ends on a line the offset away from the match, taking whole lines. */
	if (offset.lines < 0) {
		amount = (size_t)(-offset.lines);
		if (amount > position.line)
			return -1;
		target_line = position.line - amount;
	} else {
		amount = (size_t)offset.lines;
		target_line = position.line + amount;
		if (target_line >= editor->buffer.count)
			return -1;
	}

	line = line_at(editor, target_line);
	motion->target.line = target_line;
	motion->target.offset = first_nonblank(line);
	motion->linewise = 1;

	/* Succeeded. */
	return 0;
}

/*
 * Moves to a mark with ' (the first character of its line) or ` (its
 * place).  Returns 0 with the motion, or -1 when the mark is not set or
 * its line is gone.
 */
static int
motion_mark(
	struct vi_editor *editor,
	int key,
	int for_operator,
	struct motion *motion)
{
	struct vi_position at;
	struct vi_line *line;
	int name;
	int status;

	/* Reads the name of the mark. */
	name = vi_editor_key(editor);
	if (name == VI_KEY_STOP)
		return -1;

	/* Finds the place of the mark. */
	status = vi_mark_get(editor, name, &at);
	if (status != 0)
		return -1;
	if (at.line >= editor->buffer.count)
		return -1;
	line = line_at(editor, at.line);

	/* ' goes to the first character of the line of the mark, taking whole lines. */
	if (key == '\'') {
		motion->target.line = at.line;
		motion->target.offset = first_nonblank(line);
		motion->linewise = 1;
		motion->jump = 2;
		return 0;
	}

	/* ` goes to the place of the mark, or to the first character when the line has no character there. */
	motion->target = at;
	if (at.offset >= line->length)
		motion->target.offset = first_nonblank(line);
	motion->jump = 3;

	/* An operator takes the text between the cursor and the mark by rules that depend on where they are. */
	if (for_operator) {
		status = mark_range(editor, motion);
		if (status != 0)
			return -1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Works out the text an operator acts on when the movement is to a place
 * of a mark: none when the cursor is on the mark, whole lines when the
 * first place is at or before the first character of its line and the
 * second is at the start of a line, the rest of the line when the second
 * place is at or before the first character of its line, and otherwise
 * the text between the places.  Returns 0 with the range in the motion,
 * or -1 when there is none.
 */
static int
mark_range(
	struct vi_editor *editor,
	struct motion *motion)
{
	struct vi_position first;
	struct vi_position second;
	struct vi_line *first_line;
	struct vi_line *second_line;
	size_t first_text;
	size_t second_text;
	int first_at_start;
	int second_at_start;
	int before;

	/* The cursor on the mark has nothing between. */
	if (editor->cursor.line == motion->target.line && editor->cursor.offset == motion->target.offset) {
		return -1;
	}

	/* Puts the two places in order. */
	first = editor->cursor;
	second = motion->target;
	before = position_before(second, first);
	if (before) {
		first = motion->target;
		second = editor->cursor;
	}

	first_line = line_at(editor, first.line);
	second_line = line_at(editor, second.line);

	/* Where the text of each line starts. */
	first_text = first_nonblank(first_line);
	second_text = first_nonblank(second_line);

	/* Whether the first place is at or before the first character of its line, or its line is empty. */
	first_at_start = 0;
	if (first_line->length == 0 || first.offset <= first_text)
		first_at_start = 1;

	/* Whether the second place starts its line, or its line is empty. */
	second_at_start = 0;
	if (second_line->length == 0 || second.offset == 0)
		second_at_start = 1;

	/* From a line start to a line start: the lines before the second place's line. */
	motion->has_range = 1;
	if (first_at_start && second_at_start && second.line > first.line) {
		motion->linewise = 1;
		motion->inclusive = 0;
		motion->range_start.line = first.line;
		motion->range_start.offset = 0;
		motion->range_end.line = second.line - 1;
		motion->range_end.offset = 0;
		return 0;
	}

	/* A second place at the start of its text: the rest of the first place's line. */
	if (second_line->length == 0 || second.offset <= second_text) {
		motion->linewise = 0;
		motion->inclusive = 1;
		motion->range_start = first;
		motion->range_end.line = first.line;
		motion->range_end.offset = last_offset(first_line);
		return 0;
	}

	/* Otherwise the text from the first place up to the second. */
	motion->linewise = 0;
	motion->inclusive = 0;
	motion->range_start = first;
	motion->range_end = second;
	return 0;
}

/* Moves to a line, aiming at the remembered column. */
static int
motion_vertical(
	struct vi_editor *editor,
	size_t line,
	struct motion *motion)
{
	struct vi_line *target;

	/* Finds the character under the remembered column of the target line. */
	target = line_at(editor, line);
	motion->target.line = line;
	if (editor->want_column == SIZE_MAX) {
		motion->target.offset = last_offset(target);
	} else {
		motion->target.offset = vi_text_offset_at_column(target->text, target->length, editor->want_column);
	}

	/* A vertical movement takes whole lines and keeps aiming at the column. */
	motion->linewise = 1;
	motion->keep_column = 1;

	/* Succeeded. */
	return 0;
}

/* Moves to a column of the line, counted from 1 on the screen. */
static void
motion_bar(
	struct vi_editor *editor,
	unsigned long count,
	struct motion *motion)
{
	struct vi_line *line;
	size_t offset;
	size_t last;

	/* Finds the character under the column, or the last one when the line is shorter. */
	line = line_at(editor, editor->cursor.line);
	offset = vi_text_offset_at_column(line->text, line->length, (size_t)(count - 1));
	last = last_offset(line);
	if (offset > last)
		offset = last;

	/* Tells where the movement ends; the character at the column is not taken in. */
	motion->target.offset = offset;
}

/*
 * Moves by the structure of the text: to the matching bracket with %, or
 * to a sentence, paragraph or section boundary with ( ) { } [[ and ]].
 * Returns 0 with the motion, or -1 when there is nowhere to go.
 */
static int
motion_structure(
	struct vi_editor *editor,
	int key,
	unsigned long count,
	int for_operator,
	struct motion *motion)
{
	struct vi_text_motion found;
	enum vi_boundary kind;
	int forward;
	int next;
	int status;

	/* % finds the bracket that pairs with the one under or after the cursor. */
	if (key == '%') {
		status = vi_motion_match(editor, for_operator, &found);
		if (status != 0)
			return -1;
	} else {
		/* The other keys name a boundary and a direction; [[ and ]] take a second key. */
		kind = VI_BOUNDARY_SENTENCE;
		forward = 1;
		if (key == '(')
			forward = 0;
		if (key == '{' || key == '}')
			kind = VI_BOUNDARY_PARAGRAPH;
		if (key == '{')
			forward = 0;
		if (key == '[' || key == ']') {
			next = vi_editor_key(editor);
			if (next != key)
				return -1;
			kind = VI_BOUNDARY_SECTION;
			if (key == '[')
				forward = 0;
		}
		status = vi_motion_boundary(editor, kind, forward, count, for_operator, &found);
		if (status != 0)
			return -1;
	}

	/* Tells where the movement ends, and that a later return should come back to the place before it. */
	motion->target = found.target;
	motion->linewise = found.linewise;
	motion->inclusive = found.inclusive;
	motion->jump = 1;

	/* Succeeded. */
	return 0;
}

/*
 * Works out where a movement key goes.  Returns 0 with the motion, -1 for
 * a key that is no movement or cannot move, or -2 when a message already
 * says why.
 */
static int
motion(
	struct vi_editor *editor,
	int key,
	unsigned long count,
	int has_count,
	int for_operator,
	struct motion *motion)
{
	struct vi_line *line;
	size_t offset;
	size_t last;
	size_t index;
	size_t last_line;
	int big;
	int next;
	int status;

	/* Starts from the cursor, character-wise and exclusive. */
	memset(motion, 0, sizeof(*motion));
	motion->target = editor->cursor;
	line = line_at(editor, editor->cursor.line);
	last_line = editor->buffer.count - 1;

	/* Chooses the movement by its key. */
	switch (key) {
	case 'h':
	case VI_KEY_LEFT:
	case VI_KEY_BACKSPACE:
	case VI_KEY_ERASE:
		/* Back count characters on the line. */
		if (editor->cursor.offset == 0)
			return -1;
		offset = editor->cursor.offset;
		while (count > 0 && offset > 0) {
			offset = vi_text_previous(line->text, line->length, offset);
			count--;
		}

		/* Tells where the movement ends. */
		motion->target.offset = offset;
		return 0;
	case 'l':
	case ' ':
	case VI_KEY_RIGHT:
		/* Forward count characters; an operator may reach the end of the line. */
		offset = editor->cursor.offset;
		last = last_offset(line);
		if (!for_operator) {
			/* A movement without an operator cannot go past the last character. */
			if (offset >= last)
				return -1;
		}
		while (count > 0 && offset < line->length) {
			offset = vi_text_next(line->text, line->length, offset);
			count--;
		}

		/* Without an operator the cursor stays on the last character of the line. */
		if (!for_operator) {
			if (offset > last)
				offset = last;
		}

		/* Tells where the movement ends. */
		motion->target.offset = offset;
		return 0;
	case '0':
	case VI_KEY_HOME:
		motion->target.offset = 0;
		return 0;
	case '^':
		motion->target.offset = first_nonblank(line);
		return 0;
	case '$':
	case VI_KEY_END:
		/* The last character of the line count-1 lines down. */
		index = editor->cursor.line + (size_t)(count - 1);
		if (index > last_line)
			return -1;
		motion->target.line = index;
		motion->target.offset = last_offset(line_at(editor, index));
		motion->inclusive = 1;

		/* An operator from before the text of the line takes whole lines when it spans several. */
		offset = first_nonblank(line);
		if (for_operator && count > 1 && editor->cursor.offset <= offset) {
			motion->linewise = 1;
			motion->inclusive = 0;
		}
		return 0;
	case '_':
		/* The first character of the line count-1 lines down, taking whole lines. */
		index = editor->cursor.line + (size_t)(count - 1);
		if (index > last_line)
			return -1;
		motion->target.line = index;
		motion->target.offset = first_nonblank(line_at(editor, index));
		motion->linewise = 1;
		return 0;
	case '|':
		motion_bar(editor, count, motion);
		return 0;
	case '%':
	case '(':
	case ')':
	case '{':
	case '}':
	case '[':
	case ']':
		status = motion_structure(editor, key, count, for_operator, motion);
		return status;
	case 'j':
	case VI_KEY_DOWN:
	case VI_KEY_NEWLINE:
	case VI_KEY_CONTROL_N:
		/* The last line has no line below to move to. */
		if (editor->cursor.line == last_line)
			return -1;
		index = editor->cursor.line + (size_t)count;
		if (index > last_line || index < editor->cursor.line)
			index = last_line;
		status = motion_vertical(editor, index, motion);
		return status;
	case 'k':
	case VI_KEY_UP:
	case VI_KEY_CONTROL_P:
		/* The first line has no line above to move to. */
		if (editor->cursor.line == 0)
			return -1;
		index = 0;
		if ((size_t)count < editor->cursor.line)
			index = editor->cursor.line - (size_t)count;
		status = motion_vertical(editor, index, motion);
		return status;
	case '+':
	case VI_KEY_RETURN:
		/* The first character of a later line. */
		if (editor->cursor.line == last_line)
			return -1;
		index = editor->cursor.line + (size_t)count;
		if (index > last_line || index < editor->cursor.line)
			index = last_line;
		motion->target.line = index;
		motion->target.offset = first_nonblank(line_at(editor, index));
		motion->linewise = 1;
		return 0;
	case '-':
		/* The first character of an earlier line. */
		if (editor->cursor.line == 0)
			return -1;
		index = 0;
		if ((size_t)count < editor->cursor.line)
			index = editor->cursor.line - (size_t)count;
		motion->target.line = index;
		motion->target.offset = first_nonblank(line_at(editor, index));
		motion->linewise = 1;
		return 0;
	case 'w':
	case 'W':
		/* The capital letters move by words of anything but blanks. */
		big = 0;
		if (key == 'W')
			big = 1;
		status = motion_word_forward(editor, count, big, for_operator, motion);
		return status;
	case 'e':
	case 'E':
		big = 0;
		if (key == 'E')
			big = 1;
		status = motion_word_end(editor, count, big, motion);
		return status;
	case 'b':
	case 'B':
		big = 0;
		if (key == 'B')
			big = 1;
		status = motion_word_backward(editor, count, big, motion);
		return status;
	case 'G':
		/* Line count, or the last line without a count. */
		index = last_line;
		if (has_count) {
			index = (size_t)count - 1;
			if (index > last_line)
				index = last_line;
		}

		/* Tells where the movement ends: the first character of the line. */
		motion->target.line = index;
		motion->target.offset = first_nonblank(line_at(editor, index));
		motion->linewise = 1;
		motion->jump = 2;
		return 0;
	case 'g':
		/* gg: line count, or the first line without a count. */
		next = vi_editor_key(editor);
		if (next != 'g')
			return -1;
		index = 0;
		if (has_count) {
			index = (size_t)count - 1;
			if (index > last_line)
				index = last_line;
		}

		/* Tells where the movement ends: the first character of the line. */
		motion->target.line = index;
		motion->target.offset = first_nonblank(line_at(editor, index));
		motion->linewise = 1;
		return 0;
	case 'H':
	case 'M':
	case 'L':
		/* A line of the screen: count from the top or the bottom, or the middle. */
		if (key == 'H') {
			index = editor->top + (size_t)(count - 1);
			if (index > editor->bottom)
				index = editor->bottom;
		} else if (key == 'L') {
			index = editor->top;
			if ((size_t)(count - 1) < editor->bottom - editor->top)
				index = editor->bottom - (size_t)(count - 1);
		} else {
			index = editor->top + (editor->bottom - editor->top) / 2;
		}

		/* Holds the line to the buffer. */
		if (index > last_line)
			index = last_line;
		motion->target.line = index;
		motion->target.offset = first_nonblank(line_at(editor, index));
		motion->linewise = 1;
		motion->jump = 2;
		return 0;
	case 'f':
	case 'F':
	case 't':
	case 'T':
		status = motion_find(editor, key, count, 0, motion);
		return status;
	case ';':
	case ',':
		status = motion_find(editor, key, count, key, motion);
		return status;
	case '/':
	case '?':
	case 'n':
	case 'N':
		status = motion_search(editor, key, count, for_operator, motion);
		return status;
	case '\'':
	case '`':
		status = motion_mark(editor, key, for_operator, motion);
		return status;
	default:
		return -1;
	}
}

/*
 * Copies the text between two positions into a register.  Line-wise, the
 * lines from the start's to the end's are copied whole; otherwise the
 * text from start up to, not including, end.
 */
static int
text_between(
	struct vi_editor *editor,
	struct vi_position start,
	struct vi_position end,
	int linewise,
	struct vi_register *copy)
{
	struct vi_line *line;
	size_t index;
	size_t size;
	size_t from;
	size_t to;
	char *text;

	/* Measures the text: each line's part and a newline between or after lines. */
	size = 0;
	for (index = start.line; index <= end.line; index++) {
		line = line_at(editor, index);
		from = 0;
		to = line->length;
		if (!linewise && index == start.line)
			from = start.offset;
		if (!linewise && index == end.line)
			to = end.offset;
		size += to - from;
		if (linewise || index != end.line)
			size++;
	}

	/* Allocates the copy, never empty so that it can always be released. */
	text = malloc(size + 1);
	if (text == NULL)
		return ENOMEM;

	/* Copies each line's part. */
	size = 0;
	for (index = start.line; index <= end.line; index++) {
		line = line_at(editor, index);
		from = 0;
		to = line->length;
		if (!linewise && index == start.line)
			from = start.offset;
		if (!linewise && index == end.line)
			to = end.offset;
		memcpy(text + size, line->text + from, to - from);
		size += to - from;
		if (linewise || index != end.line) {
			text[size] = '\n';
			size++;
		}
	}

	/* Ends the copy with a NUL. */
	text[size] = '\0';

	/* Hands the copy to the caller. */
	copy->text = text;
	copy->length = size;
	copy->linewise = linewise;

	/* Succeeded: the caller owns the copy. */
	return 0;
}

/*
 * Gives a copy of deleted or yanked text to the buffer the command named,
 * and to the unnamed one, and lets go of an empty copy.  The numbered
 * buffers shift when shift is set.  Returns 0, or an error the buffer
 * could not take the text for.
 */
static int
store_text(
	struct vi_editor *editor,
	struct vi_register *copy,
	int shift)
{
	/* Text of nothing leaves the buffers as they were. */
	if (copy->length == 0) {
		free(copy->text);
		return 0;
	}

	/* The buffers take over the copy. */
	return vi_register_store(editor, editor->register_name, copy, shift);
}

/* Deletes whole lines, keeping one empty line when all of them go. */
static int
delete_lines(
	struct vi_editor *editor,
	size_t first,
	size_t last)
{
	int error;

	/* Deleting every line keeps the first, emptied, since the buffer always has a line. */
	if (first == 0 && last + 1 == editor->buffer.count) {
		/* The lines after the first go in one step. */
		if (last > 0) {
			error = vi_edit(editor, VI_CHANGE_DELETE_LINE, 1, 0, "", last);
			if (error != 0)
				return error;
		}

		/* The first line's text goes. */
		error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, 0, 0, "", editor->buffer.lines[0].length);
		if (error != 0)
			return error;
		return 0;
	}

	/* Otherwise the lines go in one step. */
	error = vi_edit(editor, VI_CHANGE_DELETE_LINE, first, 0, "", last - first + 1);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Deletes the text from start up to, not including, end, joining the lines it spans. */
static int
delete_between(
	struct vi_editor *editor,
	struct vi_position start,
	struct vi_position end)
{
	size_t length;
	size_t middle;
	int error;

	/* Within one line, the bytes between go. */
	if (start.line == end.line) {
		error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, start.line, start.offset, "", end.offset - start.offset);
		if (error != 0)
			return error;
		return 0;
	}

	/* The rest of the first line goes. */
	length = line_at(editor, start.line)->length - start.offset;
	error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, start.line, start.offset, "", length);
	if (error != 0)
		return error;

	/* The lines in between go whole, in one step. */
	middle = end.line - start.line - 1;
	if (middle > 0) {
		error = vi_edit(editor, VI_CHANGE_DELETE_LINE, start.line + 1, 0, "", middle);
		if (error != 0)
			return error;
	}

	/* The start of the last line goes, and what is left joins the first. */
	error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, start.line + 1, 0, "", end.offset);
	if (error != 0)
		return error;

	/* Joins what is left of the last line onto the first. */
	error = vi_edit(editor, VI_CHANGE_JOIN_LINE, start.line, 0, "", 0);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reads what an operator acts on: the movement, with a count of its own
 * that multiplies the first, or the operator's own key doubled for whole
 * lines.  Works out the text it covers, from start up to end, which is set
 * in order and, for a line-wise movement, to the starts of the lines.
 *
 * Returns 0, or -1 when there is nothing to do (a bell rang, or a message
 * says why).  empty is set when the text covers no character.
 */
static int
operator_range(
	struct vi_editor *editor,
	int operator_key,
	unsigned long count,
	struct motion *moved,
	struct vi_position *start,
	struct vi_position *end,
	int *empty)
{
	struct vi_line *line;
	unsigned long inner_count;
	int has_inner_count;
	int at_word_end;
	int reversed;
	int big;
	int key;
	int status;
	int class;

	/* Reads the movement, with a count of its own that multiplies the first. */
	key = vi_editor_key(editor);
	key = read_count(editor, key, &inner_count, &has_inner_count);
	if (key == VI_KEY_STOP)
		return -1;
	count = count * inner_count;
	if (count > VI_COUNT_LIMIT)
		count = VI_COUNT_LIMIT;

	/* The doubled key (dd, cc, yy) acts on count whole lines. */
	if (key == operator_key) {
		/* Refuses a count of more lines than the buffer has from the cursor on. */
		if (editor->cursor.line + (size_t)(count - 1) >= editor->buffer.count) {
			vi_bell(editor);
			return -1;
		}

		/* Describes the movement as the whole lines down from the cursor's. */
		memset(moved, 0, sizeof(*moved));
		moved->target.line = editor->cursor.line + (size_t)(count - 1);
		moved->linewise = 1;
	} else {
		/* cw changes to the end of the word, unless the cursor is on a blank. */
		at_word_end = 0;
		if (operator_key == 'c') {
			if (key == 'w' || key == 'W') {
				big = 0;
				if (key == 'W')
					big = 1;
				class = class_at(editor, editor->cursor, big);
				if (class != CLASS_BLANK && class != CLASS_EMPTY) {
					key = 'e';
					if (big)
						key = 'E';
					at_word_end = word_ends_at(editor, editor->cursor, big);
				}
			}
		}

		/* Works out where the movement goes; a failed one changes nothing. */
		status = motion(editor, key, count, has_inner_count, 1, moved);
		if (status != 0) {
			/* A key that is no movement rings the bell; a movement that failed with a message says why itself. */
			if (status == -1)
				vi_bell(editor);
			return -1;
		}

		/* cw on the last character of a word changes that character alone. */
		if (at_word_end && count == 1)
			moved->target = editor->cursor;
	}

	/* Remembers which movement it was. */
	moved->key = key;

	/* Puts the two ends in order. */
	*start = editor->cursor;
	*end = moved->target;
	reversed = position_before(*end, *start);
	if (reversed) {
		*start = moved->target;
		*end = editor->cursor;
	}

	/* A movement that works out its own range gives the ends itself. */
	if (moved->has_range) {
		*start = moved->range_start;
		*end = moved->range_end;
	}

	/* An inclusive movement takes in the character at its end. */
	if (!moved->linewise && moved->inclusive) {
		line = line_at(editor, end->line);
		end->offset = vi_text_next(line->text, line->length, end->offset);
	}

	/* Line-wise, the lines are taken from their starts. */
	if (moved->linewise) {
		start->offset = 0;
		end->offset = 0;
	}

	/* A character-wise movement that covers nothing covers no text. */
	*empty = 0;
	if (!moved->linewise) {
		if (start->line == end->line && start->offset == end->offset)
			*empty = 1;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Runs the d, c or y operator: reads the movement or the doubled key that
 * says what it acts on, copies that text to the register, and deletes it
 * for d and c, starting insert mode for c.
 */
static void
operator(
	struct vi_editor *editor,
	int operator_key,
	unsigned long count)
{
	struct motion moved;
	struct vi_register copy;
	struct vi_position start;
	struct vi_position end;
	int shift;
	int far;
	int empty;
	int status;
	int error;

	/* Reads the movement and works out the text. */
	status = operator_range(editor, operator_key, count, &moved, &start, &end, &empty);
	if (status != 0)
		return;

	/* Refuses an empty text, except for c, which still starts typing. */
	if (empty && operator_key != 'c') {
		vi_bell(editor);
		return;
	}

	/* Copies the text into the register. */
	error = text_between(editor, start, end, moved.linewise, &copy);
	if (error != 0) {
		report_error(editor, error);
		return;
	}

	/* A delete of whole lines, of several lines, or by a far movement sends the numbered buffers on. */
	shift = 0;
	far = 0;
	if (moved.key > 0 && moved.key < 0x100)
		far = strchr("%`/?(){}Nn", moved.key) != NULL;

	/* A yank leaves the numbered buffers alone. */
	if (operator_key != 'y') {
		if (moved.linewise || start.line != end.line)
			shift = 1;
		else if (far)
			shift = 1;
	}

	/* Makes the copy what p and P put. */
	error = store_text(editor, &copy, shift);
	if (error != 0) {
		report_error(editor, error);
		return;
	}

	/* y only copies; the cursor goes to the start of the text, keeping its column for lines. */
	if (operator_key == 'y') {
		if (moved.linewise) {
			editor->cursor.line = start.line;
		} else {
			editor->cursor = start;
		}

		/* y is done once the text is copied. */
		return;
	}

	/* d and c delete the text. */
	if (moved.linewise) {
		if (operator_key == 'c') {
			/* c keeps the first line, emptied, to type into. */
			error = 0;
			if (end.line > start.line)
				error = delete_lines(editor, start.line + 1, end.line);
			if (error == 0)
				error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, start.line, 0, "", line_at(editor, start.line)->length);
		} else {
			error = delete_lines(editor, start.line, end.line);
		}
	} else {
		error = delete_between(editor, start, end);
	}

	/* Reports a delete the buffer could not take. */
	if (error != 0) {
		report_error(editor, error);
		return;
	}

	/* The cursor goes to where the text was. */
	editor->cursor = start;
	if (moved.linewise && operator_key == 'd') {
		vi_cursor_clamp(editor);
		vi_cursor_first_nonblank(editor);
	}

	/* c goes on to insert in place of the text. */
	if (operator_key == 'c') {
		editor->insert_label = "-- CHANGE --";
		insert_mode(editor, 1, 0);
	}
}

/*
 * Takes typed text into the buffer until ESC.  With a count, text typed
 * on one line is put in count times in all (5i- makes -----).
 */
static void
insert_mode(
	struct vi_editor *editor,
	unsigned long count,
	int supplied)
{
	struct vi_line *line;
	int key;
	int done;

	/* The cursor may now rest at the end of the line; the typed text starts here. */
	editor->mode = VI_MODE_INSERT;
	editor->insert_start = editor->cursor;
	editor->indent_active = supplied;
	editor->indent_restore = 0;

	/* Takes keys until ESC or CONTROL-C, or until the editor stops. */
	for (;;) {
		key = vi_editor_key(editor);
		done = key_ends_input(key);
		if (done) {
			/* A word typed last may be an abbreviation, and an indent nothing was typed after is taken back. */
			if (key != VI_KEY_STOP) {
				expand_abbreviation(editor);
				remove_supplied_indent(editor);
			}

			break;
		}

		insert_key(editor, key);
	}

	/* A count puts the typed text in again. */
	if (count > 1 && key != VI_KEY_STOP)
		insert_repeat(editor, count);

	/* Back in command mode the cursor steps back onto the last character typed. */
	editor->mode = VI_MODE_COMMAND;
	line = line_at(editor, editor->cursor.line);
	if (editor->cursor.offset > 0)
		editor->cursor.offset = vi_text_previous(line->text, line->length, editor->cursor.offset);
	vi_cursor_clamp(editor);
}

/* Does what one key typed in insert mode does. */
static void
insert_key(
	struct vi_editor *editor,
	int key)
{
	struct vi_line *line;
	struct motion moved;
	char text[8];
	size_t length;
	size_t start;
	size_t offset;
	enum char_class class;
	enum char_class previous_class;
	struct vi_position position;
	int status;
	int error;
	int typed;

	/* Finds the cursor's line. */
	line = line_at(editor, editor->cursor.line);
	error = 0;

	/* Chooses what the key does. */
	switch (key) {
	case VI_KEY_RETURN:
	case VI_KEY_NEWLINE:
		/* A word typed last may be an abbreviation; then splits the line at the cursor. */
		expand_abbreviation(editor);
		error = insert_newline(editor);
		break;
	case VI_KEY_CONTROL_D:
		/* Takes a shiftwidth off the indent, when autoindent is on. */
		error = insert_control_d(editor);
		break;
	case VI_KEY_BACKSPACE:
	case VI_KEY_ERASE:
		/* Erases the character before the cursor, or joins with the line above. */
		if (editor->cursor.offset > 0) {
			start = vi_text_previous(line->text, line->length, editor->cursor.offset);
			error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, start, "", editor->cursor.offset - start);
			if (error == 0)
				editor->cursor.offset = start;
		} else if (editor->cursor.line > 0) {
			offset = line_at(editor, editor->cursor.line - 1)->length;
			error = vi_edit(editor, VI_CHANGE_JOIN_LINE, editor->cursor.line - 1, 0, "", 0);
			if (error == 0) {
				editor->cursor.line--;
				editor->cursor.offset = offset;
			}
		} else {
			vi_bell(editor);
		}

		break;
	case VI_KEY_DELETE:
		/* Deletes the character under the cursor, or joins with the line below. */
		if (editor->cursor.offset < line->length) {
			offset = vi_text_next(line->text, line->length, editor->cursor.offset);
			error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, editor->cursor.offset, "", offset - editor->cursor.offset);
		} else if (editor->cursor.line + 1 < editor->buffer.count) {
			error = vi_edit(editor, VI_CHANGE_JOIN_LINE, editor->cursor.line, 0, "", 0);
		} else {
			vi_bell(editor);
		}

		break;
	case VI_KEY_CONTROL_W:
		/* Erases the word before the cursor, and the blanks after it. */
		position = editor->cursor;
		while (position.offset > 0) {
			offset = vi_text_previous(line->text, line->length, position.offset);
			position.offset = offset;
			class = class_at(editor, position, 0);
			if (class != CLASS_BLANK) {
				position.offset = offset;
				break;
			}
		}

		/* Finds the class of the word the blanks led back to. */
		class = class_at(editor, position, 0);
		while (position.offset > 0) {
			offset = vi_text_previous(line->text, line->length, position.offset);
			position.offset = offset;
			previous_class = class_at(editor, position, 0);
			if (previous_class != class) {
				position.offset = vi_text_next(line->text, line->length, offset);
				break;
			}
		}

		/* Erases the word and the blanks after it, if there is any. */
		if (position.offset < editor->cursor.offset) {
			error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, position.offset, "", editor->cursor.offset - position.offset);
			if (error == 0)
				editor->cursor.offset = position.offset;
		}

		break;
	case VI_KEY_CONTROL_U:
		/* Erases everything before the cursor on the line. */
		if (editor->cursor.offset > 0) {
			error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, 0, "", editor->cursor.offset);
			if (error == 0)
				editor->cursor.offset = 0;
		}

		break;
	case VI_KEY_LEFT:
	case VI_KEY_RIGHT:
	case VI_KEY_UP:
	case VI_KEY_DOWN:
	case VI_KEY_HOME:
	case VI_KEY_END:
		/* A movement ends one undoable change and starts the next. */
		vi_undo_end(editor);
		(void)vi_undo_begin(editor);

		/* Moves the cursor, which may rest at the end of the line. */
		if (key == VI_KEY_LEFT) {
			editor->cursor.offset = vi_text_previous(line->text, line->length, editor->cursor.offset);
		} else if (key == VI_KEY_RIGHT) {
			editor->cursor.offset = vi_text_next(line->text, line->length, editor->cursor.offset);
		} else if (key == VI_KEY_HOME) {
			editor->cursor.offset = 0;
		} else if (key == VI_KEY_END) {
			editor->cursor.offset = line->length;
		} else {
			status = motion(editor, key, 1, 0, 0, &moved);
			if (status == 0)
				editor->cursor = moved.target;
		}

		/* Remembers the column, except after a vertical movement, which keeps aiming at the old one. */
		if (key != VI_KEY_UP && key != VI_KEY_DOWN) {
			line = line_at(editor, editor->cursor.line);
			editor->want_column = vi_text_column(line->text, line->length, editor->cursor.offset);
		}

		/* Text typed after a movement is what a count repeats. */
		editor->insert_start = editor->cursor;
		break;
	default:
		/* A typed character goes in at the cursor; other control keys are refused. */
		typed = key_is_text(key);
		if (!typed) {
			vi_bell(editor);
			break;
		}

		/* A word ends at a character that is not part of a word; it may be an abbreviation. */
		if (!is_word_key(key))
			expand_abbreviation(editor);

		/* Reads the whole character the key starts. */
		status = read_character(editor, key, text, &length);
		if (status != 0)
			break;
		error = insert_text(editor, text, length);
		editor->indent_active = 0;

		/* A closing bracket shows its partner for a moment; a long line is broken at the margin. */
		if (error == 0) {
			if (editor->options.showmatch && length == 1 && (text[0] == ')' || text[0] == ']' || text[0] == '}'))
				show_match(editor, (unsigned char)text[0]);
			if (editor->options.wrapmargin > 0 && key != ' ' && key != VI_KEY_TAB)
				wrap_line(editor);
		}

		break;
	}

	/* Tells of an edit the buffer could not take. */
	if (error != 0)
		report_error(editor, error);
}

/* Inserts text without newlines at the cursor and moves the cursor after it. */
static int
insert_text(
	struct vi_editor *editor,
	const char *text,
	size_t length)
{
	int error;

	/* Puts the text in at the cursor. */
	error = vi_edit(editor, VI_CHANGE_INSERT_TEXT, editor->cursor.line, editor->cursor.offset, text, length);
	if (error != 0)
		return error;

	/* Moves the cursor past the text. */
	editor->cursor.offset += length;

	/* Succeeded. */
	return 0;
}

/*
 * Puts the register's text after the cursor with p or before it with P,
 * count times.
 */
static void
command_put(
	struct vi_editor *editor,
	int before,
	unsigned long count)
{
	const struct vi_register *yank;
	struct vi_line *line;
	struct vi_position at;
	size_t index;
	size_t start;
	size_t first_line;
	size_t first_offset;
	size_t size;
	char *block;
	int newlines;
	int error;

	/* Finds the register the command named, or the unnamed one. */
	yank = vi_register_get(editor, editor->register_name);

	/* An empty register has nothing to put. */
	if (yank == NULL) {
		if (editor->register_name == 0)
			vi_message(editor, "Nothing in buffer");
		else if (editor->register_name >= 'A' && editor->register_name <= 'Z')
			(void)snprintf(editor->message, sizeof(editor->message), "Buffer %c is empty", editor->register_name - 'A' + 'a');
		else
			(void)snprintf(editor->message, sizeof(editor->message), "Buffer %c is empty", editor->register_name);

		/* The bell ends what an @ command had left. */
		vi_bell(editor);
		return;
	}

	/* Line-wise text goes in as whole lines below or above the cursor's line. */
	if (yank->linewise) {
		at.line = editor->cursor.line + 1;
		if (before)
			at.line = editor->cursor.line;
		first_line = at.line;

		/* The copies go in as one block of lines, which must stay within the file size limit. */
		if (yank->length > VI_FILE_SIZE_LIMIT / count) {
			report_error(editor, EFBIG);
			return;
		}

		/* Allocates a block that holds all the copies. */
		size = yank->length * (size_t)count;
		block = malloc(size + 1);
		if (block == NULL) {
			report_error(editor, ENOMEM);
			return;
		}

		/* Fills the block with the copies. */
		for (index = 0; index < (size_t)count; index++)
			memcpy(block + index * yank->length, yank->text, yank->length);
		error = vi_edit(editor, VI_CHANGE_INSERT_LINE, at.line, 0, block, size);
		free(block);
		if (error != 0) {
			report_error(editor, error);
			return;
		}

		/* The cursor goes to the first line put in. */
		editor->cursor.line = first_line;
		vi_cursor_first_nonblank(editor);
		return;
	}

	/* Character-wise text goes in after or at the cursor's character. */
	line = line_at(editor, editor->cursor.line);
	at = editor->cursor;
	if (!before && line->length != 0)
		at.offset = vi_text_next(line->text, line->length, at.offset);
	first_line = at.line;
	first_offset = at.offset;

	/* Inserts each piece between newlines, splitting the line at each newline. */
	newlines = 0;
	while (count > 0) {
		count--;
		start = 0;
		for (index = 0; index <= yank->length; index++) {
			if (index < yank->length && yank->text[index] != '\n')
				continue;

			/* The piece before the newline, or before the end. */
			if (index > start) {
				error = vi_edit(editor, VI_CHANGE_INSERT_TEXT, at.line, at.offset, yank->text + start, index - start);
				if (error != 0) {
					report_error(editor, error);
					return;
				}

				/* Moves past the piece put in. */
				at.offset += index - start;
			}

			/* The newline splits the line. */
			if (index < yank->length) {
				error = vi_edit(editor, VI_CHANGE_SPLIT_LINE, at.line, at.offset, "", 0);
				if (error != 0) {
					report_error(editor, error);
					return;
				}

				/* Moves to the start of the new line. */
				at.line++;
				at.offset = 0;
				newlines = 1;
			}

			/* The next piece starts after the newline. */
			start = index + 1;
		}
	}

	/* Text of one line leaves the cursor on its last character; more lines, at its start. */
	if (newlines) {
		editor->cursor.line = first_line;
		editor->cursor.offset = first_offset;
	} else {
		line = line_at(editor, at.line);
		editor->cursor.line = at.line;
		editor->cursor.offset = vi_text_previous(line->text, line->length, at.offset);
	}
}

/* Deletes count characters under and after the cursor (x), or before it (X). */
static void
command_delete_characters(
	struct vi_editor *editor,
	unsigned long count,
	int backward)
{
	struct vi_line *line;
	struct vi_position start;
	struct vi_position end;
	struct vi_register copy;
	int error;

	/* Finds the cursor's line, which the characters are taken from. */
	line = line_at(editor, editor->cursor.line);
	start = editor->cursor;
	end = editor->cursor;

	/* Measures the characters, stopping at the line's ends. */
	if (backward) {
		while (count > 0 && start.offset > 0) {
			start.offset = vi_text_previous(line->text, line->length, start.offset);
			count--;
		}
	} else {
		while (count > 0 && end.offset < line->length) {
			end.offset = vi_text_next(line->text, line->length, end.offset);
			count--;
		}
	}

	/* Nothing to delete rings the bell. */
	if (start.offset == end.offset) {
		vi_bell(editor);
		return;
	}

	/* The characters go to the register, then out of the line. */
	error = text_between(editor, start, end, 0, &copy);
	if (error != 0) {
		report_error(editor, error);
		return;
	}

	/* Makes the copy what p and P put. */
	error = store_text(editor, &copy, 0);
	if (error != 0) {
		report_error(editor, error);
		return;
	}

	/* Takes the characters out of the line. */
	error = delete_between(editor, start, end);
	if (error != 0) {
		report_error(editor, error);
		return;
	}

	/* The cursor goes to where the characters were. */
	editor->cursor = start;
}

/* Replaces count characters with one typed character (r); r RETURN splits the line. */
static void
command_replace(
	struct vi_editor *editor,
	unsigned long count)
{
	struct vi_line *line;
	struct vi_position end;
	char text[8];
	size_t length;
	unsigned long replaced;
	int key;
	int status;
	int error;

	/* Finds the cursor's line. */
	line = line_at(editor, editor->cursor.line);

	/* Reads the replacing character; ESC cancels. */
	key = vi_editor_key(editor);
	if (key == VI_KEY_ESCAPE || key == VI_KEY_STOP)
		return;

	/* Measures count characters, which must all be on the line. */
	replaced = count;
	end = editor->cursor;
	while (count > 0) {
		/* Refuses a count of more characters than the line has. */
		if (end.offset >= line->length) {
			vi_bell(editor);
			return;
		}

		/* Steps over one character. */
		end.offset = vi_text_next(line->text, line->length, end.offset);
		count--;
	}

	/* RETURN replaces the characters with a line break. */
	if (key == VI_KEY_RETURN || key == VI_KEY_NEWLINE) {
		error = delete_between(editor, editor->cursor, end);
		if (error == 0)
			error = vi_edit(editor, VI_CHANGE_SPLIT_LINE, editor->cursor.line, editor->cursor.offset, "", 0);
		if (error != 0) {
			report_error(editor, error);
			return;
		}

		/* The cursor goes to the start of the new line. */
		editor->cursor.line++;
		editor->cursor.offset = 0;
		return;
	}

	/* Reads the whole character the key starts. */
	status = read_character(editor, key, text, &length);
	if (status != 0) {
		vi_bell(editor);
		return;
	}

	/* Deletes the characters and puts the new one in for each. */
	count = replaced;
	error = delete_between(editor, editor->cursor, end);
	if (error != 0) {
		report_error(editor, error);
		return;
	}

	/* Puts the new character in once for each deleted one. */
	end = editor->cursor;
	while (count > 0) {
		error = vi_edit(editor, VI_CHANGE_INSERT_TEXT, end.line, end.offset, text, length);
		if (error != 0) {
			report_error(editor, error);
			return;
		}

		/* Moves past the character put in. */
		end.offset += length;
		count--;
	}

	/* The cursor ends on the last replaced character. */
	editor->cursor.offset = end.offset - length;
}

/* Joins count lines into one (J), at least two, with one space between their texts. */
static void
command_join(
	struct vi_editor *editor,
	unsigned long count)
{
	struct vi_line *first;
	struct vi_line *next;
	size_t length;
	size_t blanks;
	int add_space;
	int error;

	/* J joins count lines, which is count - 1 joins, and at least one. */
	if (count > 1)
		count--;

	/* There must be a line below to join. */
	if (editor->cursor.line + 1 >= editor->buffer.count) {
		vi_bell(editor);
		return;
	}

	/* Joins the line below onto the cursor's line, count times. */
	while (count > 0) {
		count--;
		if (editor->cursor.line + 1 >= editor->buffer.count)
			break;

		/* Drops the leading blanks of the line below. */
		next = line_at(editor, editor->cursor.line + 1);
		blanks = 0;
		while (blanks < next->length) {
			if (next->text[blanks] != ' ' && next->text[blanks] != '\t')
				break;
			blanks++;
		}

		/* Deletes the blanks, if there are any. */
		if (blanks > 0) {
			error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line + 1, 0, "", blanks);
			if (error != 0) {
				report_error(editor, error);
				return;
			}
		}

		/* A space goes between two texts, unless one side is empty, the first ends in a blank, or the second starts with ). */
		first = line_at(editor, editor->cursor.line);
		next = line_at(editor, editor->cursor.line + 1);
		length = first->length;
		add_space = 1;
		if (length == 0)
			add_space = 0;
		else if (next->length == 0)
			add_space = 0;
		else if (first->text[length - 1] == ' ' || first->text[length - 1] == '\t')
			add_space = 0;
		else if (next->text[0] == ')')
			add_space = 0;

		/* Joins the two lines. */
		error = vi_edit(editor, VI_CHANGE_JOIN_LINE, editor->cursor.line, 0, "", 0);
		if (error != 0) {
			report_error(editor, error);
			return;
		}

		/* Puts the space in between, when the texts need one. */
		if (add_space) {
			error = vi_edit(editor, VI_CHANGE_INSERT_TEXT, editor->cursor.line, length, " ", 1);
			if (error != 0) {
				report_error(editor, error);
				return;
			}
		}

		/* The cursor goes to the join. */
		editor->cursor.offset = length;
	}
}

/* Switches the case of count ASCII letters from the cursor on (~), moving past them. */
static void
command_toggle_case(
	struct vi_editor *editor,
	unsigned long count)
{
	struct vi_line *line;
	size_t offset;
	char letter;
	int error;

	/* An empty line has nothing to switch. */
	line = line_at(editor, editor->cursor.line);
	if (line->length == 0) {
		vi_bell(editor);
		return;
	}

	/* Switches each character in turn, stopping at the end of the line. */
	offset = editor->cursor.offset;
	while (count > 0) {
		line = line_at(editor, editor->cursor.line);
		if (offset >= line->length)
			break;
		count--;

		/* Only ASCII letters change; everything else is stepped over. */
		letter = line->text[offset];
		if (letter >= 'a' && letter <= 'z')
			letter = (char)(letter - 'a' + 'A');
		else if (letter >= 'A' && letter <= 'Z')
			letter = (char)(letter - 'A' + 'a');
		if (letter != line->text[offset]) {
			error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, offset, "", 1);
			if (error == 0)
				error = vi_edit(editor, VI_CHANGE_INSERT_TEXT, editor->cursor.line, offset, &letter, 1);
			if (error != 0) {
				report_error(editor, error);
				return;
			}

			/* Finds the line again, since the edit changed it. */
			line = line_at(editor, editor->cursor.line);
		}

		/* Moves on to the next character. */
		offset = vi_text_next(line->text, line->length, offset);
	}

	/* The cursor ends after the last character switched. */
	editor->cursor.offset = offset;
}

/* Takes back count changes (u), or makes count of them again (CONTROL-R). */
static void
command_undo(
	struct vi_editor *editor,
	unsigned long count,
	int forward)
{
	int error;

	/* Steps through the history count times. */
	while (count > 0) {
		count--;
		if (forward)
			error = vi_undo_forward(editor);
		else
			error = vi_undo_back(editor);

		/* The end of the history stops the steps. */
		if (error == ENOENT) {
			if (forward)
				vi_message(editor, "Already at newest change");
			else
				vi_message(editor, "Already at oldest change");
			break;
		}

		/* Reports any other failure of the history. */
		if (error != 0) {
			report_error(editor, error);
			break;
		}
	}

	/* The history's cursor may lie past a line that no longer exists. */
	vi_cursor_clamp(editor);
}

/* Clears the terminal and draws everything again. */
static void
command_redraw(
	struct vi_editor *editor)
{
	vi_terminal_command(&editor->terminal, editor->terminal.clear_string);
	vi_screen_invalidate(editor);
}

/*
 * Runs the text of a buffer as commands (@): the name of the buffer follows,
 * or @ for the buffer run last.  The text becomes the keys that come next,
 * after the count as if it were typed before it.
 */
static void
command_execute(
	struct vi_editor *editor,
	unsigned long count,
	int has_count)
{
	int valid;
	int name;
	int status;

	/* Reads the name of the buffer. */
	name = vi_editor_key(editor);
	if (name == VI_KEY_STOP)
		return;

	/* @@ is the buffer run last. */
	if (name == '@') {
		name = editor->execute_last;
		if (name == 0) {
			vi_message(editor, "No previous buffer to execute");
			vi_bell(editor);
			return;
		}
	}

	/* Only the letters and the digits 1 to 9 name a buffer. */
	valid = buffer_name_valid(name);
	if (!valid) {
		vi_bell(editor);
		return;
	}

	/* Feeds the text in; a buffer with no text, or too many levels, is an error. */
	status = vi_execute_start(editor, name, count, has_count);
	if (status != 0)
		vi_bell(editor);
}

/*
 * Passes lines through a shell command (!): reads the movement that says
 * which lines, then the command, and runs it with the ex command for a
 * range.  In a buffer of one empty line, !! reads the output of the command
 * in instead.
 */
static void
command_filter(
	struct vi_editor *editor,
	int key,
	unsigned long count)
{
	struct motion moved;
	struct vi_position start;
	struct vi_position end;
	char command[VI_INPUT_LENGTH + 64];
	int accepted;
	int empty;
	int status;

	/* Reads the movement. */
	status = operator_range(editor, key, count, &moved, &start, &end, &empty);
	if (status != 0)
		return;

	/* The command is typed on a line of its own; ESC gives it up. */
	accepted = vi_read_line(editor, '!');
	if (!accepted)
		return;

	/* A buffer of one empty line has nothing to pass through the command, so its output is read in. */
	if (moved.key == '!' && editor->buffer.count == 1 && editor->buffer.lines[0].length == 0 && end.line == start.line && count == 1) {
		(void)snprintf(command, sizeof(command), "r !%s", editor->input);
		vi_ex_command(editor, command);
		return;
	}

	/* The lines the movement crossed go through the command. */
	(void)snprintf(command, sizeof(command), "%lu,%lu!%s", (unsigned long)start.line + 1, (unsigned long)end.line + 1, editor->input);
	vi_ex_command(editor, command);

	/* The cursor is on the first of the lines, at the first character that is not a blank. */
	editor->cursor.line = start.line;
	vi_cursor_clamp(editor);
	vi_cursor_first_nonblank(editor);
}

/*
 * Moves lines by shiftwidth to the left (<) or to the right (>): reads the
 * movement that says which lines, keeps them in the unnamed buffer as they
 * were, and runs the ex command for a range.
 */
static void
command_shift(
	struct vi_editor *editor,
	int key,
	unsigned long count)
{
	struct motion moved;
	struct vi_register copy;
	struct vi_position start;
	struct vi_position end;
	char command[64];
	int empty;
	int status;
	int error;

	/* Reads the movement. */
	status = operator_range(editor, key, count, &moved, &start, &end, &empty);
	if (status != 0)
		return;

	/* A movement that covers nothing shifts nothing. */
	if (empty) {
		vi_bell(editor);
		return;
	}

	/* The lines as they were are what p puts. */
	error = text_between(editor, start, end, 1, &copy);
	if (error != 0) {
		report_error(editor, error);
		return;
	}

	/* Keeps them in the unnamed buffer. */
	error = vi_register_store(editor, 0, &copy, 0);
	if (error != 0) {
		report_error(editor, error);
		return;
	}

	/* Shifts the lines. */
	(void)snprintf(command, sizeof(command), "%lu,%lu%c", (unsigned long)start.line + 1, (unsigned long)end.line + 1, key);
	vi_ex_command(editor, command);

	/* The cursor is on the first of the lines, at the first character that is not a blank. */
	editor->cursor.line = start.line;
	vi_cursor_clamp(editor);
	vi_cursor_first_nonblank(editor);
}

/*
 * Puts the cursor's line back as it was when the cursor came to it (U).
 *
 * What the line is now is kept in its place, so that U again undoes the U.
 */
static void
command_line_undo(
	struct vi_editor *editor)
{
	struct vi_line_undo *noted;
	struct vi_line *line;
	char *current;
	size_t current_length;
	int error;

	/* Only the line the cursor came to, and still is on, can be put back. */
	noted = &editor->line_undo;
	if (!noted->valid || noted->line != editor->cursor.line) {
		vi_bell(editor);
		return;
	}

	/* Keeps the text the line has now. */
	line = line_at(editor, editor->cursor.line);
	current_length = line->length;
	current = malloc(current_length + 1);
	if (current == NULL) {
		report_error(editor, ENOMEM);
		return;
	}

	/* Ends the copy with a NUL. */
	memcpy(current, line->text, current_length);
	current[current_length] = '\0';

	/* Replaces the text of the line, as one change. */
	error = 0;
	if (current_length > 0)
		error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, 0, "", current_length);

	/* The text noted goes in its place. */
	if (error == 0 && noted->length > 0)
		error = vi_edit(editor, VI_CHANGE_INSERT_TEXT, editor->cursor.line, 0, noted->text, noted->length);

	/* A failed change leaves the line as it was. */
	if (error != 0) {
		free(current);
		report_error(editor, error);
		return;
	}

	/* The text the line had is what U brings back next. */
	free(noted->text);
	noted->text = current;
	noted->length = current_length;
	editor->cursor.offset = 0;
}

/* Edits the alternate file again (CONTROL-^). */
static void
command_alternate(
	struct vi_editor *editor)
{
	/* Without an alternate file there is nothing to go back to. */
	if (editor->alternate_file == NULL || editor->alternate_file[0] == '\0') {
		vi_message(editor, "No alternate file");
		vi_bell(editor);
		return;
	}

	/* The ex command does it, and refuses when the buffer has unwritten changes. */
	vi_ex_command(editor, "e #");
}

/*
 * Repeats the last change (.) by feeding its keys back in, with the new
 * count in place of the old one when a count is typed.
 */
static void
command_repeat(
	struct vi_editor *editor,
	unsigned long count,
	int has_count)
{
	char digits[24];
	struct vi_keys *replay;
	struct vi_keys *repeat;
	size_t index;
	int length;

	/* Finds the keys to feed back and the keys of the change. */
	replay = &editor->replay;
	repeat = &editor->repeat;

	/* Nothing has been changed yet. */
	if (repeat->length == 0) {
		vi_bell(editor);
		return;
	}

	/* A put from a numbered buffer goes on to the next one each time it is repeated, up to 9. */
	if (repeat->length > repeat->count_end && repeat->count_start == 2 && repeat->keys[0] == '"') {
		if (repeat->keys[1] >= '1' && repeat->keys[1] <= '8') {
			if (repeat->keys[repeat->count_end] == 'p' || repeat->keys[repeat->count_end] == 'P')
				repeat->keys[1]++;
		}
	}

	/* The name of the buffer, then the count: the new one when typed, or the change's own. */
	replay->length = 0;
	replay->position = 0;
	for (index = 0; index < repeat->count_start; index++) {
		replay->keys[replay->length] = repeat->keys[index];
		replay->length++;
	}

	/* The count typed with the dot, or the count the change had. */
	if (has_count) {
		length = snprintf(digits, sizeof(digits), "%lu", count);
		for (index = 0; index < (size_t)length; index++) {
			replay->keys[replay->length] = digits[index];
			replay->length++;
		}
	} else {
		for (index = repeat->count_start; index < repeat->count_end; index++) {
			replay->keys[replay->length] = repeat->keys[index];
			replay->length++;
		}
	}

	/* Then the keys of the change after its count, as many as fit. */
	for (index = repeat->count_end; index < repeat->length; index++) {
		if (replay->length >= VI_RECORD_LENGTH)
			break;
		replay->keys[replay->length] = repeat->keys[index];
		replay->length++;
	}
}

/*
 * Scrolls by pages (CONTROL-F, CONTROL-B) or by a number of lines
 * (CONTROL-D, CONTROL-U).
 *
 * A page is the window option less two lines, count times.  CONTROL-D and
 * CONTROL-U take their own count, which the next ones use again, or the
 * scroll option.
 */
static void
command_page(
	struct vi_editor *editor,
	int key,
	unsigned long count,
	int has_count)
{
	size_t last_line;
	size_t step;
	size_t text_rows;
	size_t window;
	size_t old_top;
	size_t old_bottom;
	size_t new_top;
	size_t new_bottom;
	size_t line;
	size_t shown;

	/* Finds the last line, how many rows show text, and the size of a page. */
	last_line = editor->buffer.count - 1;
	text_rows = (size_t)editor->terminal.rows - 1;
	window = 0;
	if (editor->options.window > 0)
		window = (size_t)editor->options.window;
	old_top = editor->top;
	old_bottom = vi_screen_bottom_for(editor, old_top);

	/* Chooses the direction and the size of the step. */
	switch (key) {
	case VI_KEY_CONTROL_F:
	case VI_KEY_PAGE_DOWN:
		/* A page forward needs a last line that is not on the screen yet. */
		if (old_bottom >= last_line) {
			vi_bell(editor);
			return;
		}

		/* A small window goes to the line after the screen; otherwise count pages of window less two lines. */
		if (window < 3)
			new_top = old_bottom + 1;
		else
			new_top = old_top + (size_t)count * (window - 2);
		if (new_top > last_line)
			new_top = last_line;
		scroll_place(editor, new_top);
		new_bottom = editor->bottom;

		/* The cursor goes to the top when no line of the old screen stays, otherwise down by the lines that came in. */
		if (new_top > old_bottom) {
			line = new_top;
		} else {
			shown = new_bottom - old_bottom;
			line = editor->cursor.line + shown;
			if (line < new_top)
				line = new_top;
			if (line > new_bottom)
				line = new_bottom;
		}

		editor->cursor.line = line;
		break;
	case VI_KEY_CONTROL_B:
	case VI_KEY_PAGE_UP:
		/* A page back needs lines above the screen. */
		if (old_top == 0) {
			vi_bell(editor);
			return;
		}

		/* A small window ends the new screen on the line above the old one; otherwise count pages back. */
		if (window < 3) {
			new_top = scroll_top_for_bottom(editor, old_top - 1);
		} else {
			step = (size_t)count * (window - 2);
			new_top = 0;
			if (old_top > step)
				new_top = old_top - step;
		}

		scroll_place(editor, new_top);
		new_bottom = editor->bottom;

		/* The cursor goes to the bottom when no line of the old screen stays, otherwise up by the lines that came in. */
		if (new_bottom < old_top) {
			line = new_bottom;
		} else {
			shown = old_top - new_top;
			line = 0;
			if (editor->cursor.line > shown)
				line = editor->cursor.line - shown;
			if (line < new_top)
				line = new_top;
			if (line > new_bottom)
				line = new_bottom;
		}

		editor->cursor.line = line;
		break;
	case VI_KEY_CONTROL_D:
		/* The last line cannot go further down. */
		if (editor->cursor.line >= last_line) {
			vi_bell(editor);
			return;
		}

		/* A count is kept for the next CONTROL-D and CONTROL-U; without one the kept count, or the scroll option, is used. */
		if (has_count)
			editor->scroll_count = (size_t)count;
		step = editor->scroll_count;
		if (step == 0 && editor->options.scroll > 0)
			step = (size_t)editor->options.scroll;
		if (step == 0)
			step = text_rows / 2;
		if (step == 0)
			step = 1;

		/* The cursor and the top of the screen both move down. */
		editor->cursor.line += step;
		if (editor->cursor.line > last_line)
			editor->cursor.line = last_line;
		new_top = editor->top + step;
		if (new_top > editor->cursor.line)
			new_top = editor->cursor.line;
		scroll_place(editor, new_top);
		break;
	default:
		/* The first line cannot go further up. */
		if (editor->cursor.line == 0) {
			vi_bell(editor);
			return;
		}

		/* The count is kept and used as for CONTROL-D. */
		if (has_count)
			editor->scroll_count = (size_t)count;
		step = editor->scroll_count;
		if (step == 0 && editor->options.scroll > 0)
			step = (size_t)editor->options.scroll;
		if (step == 0)
			step = text_rows / 2;
		if (step == 0)
			step = 1;

		/* The cursor and the top of the screen both move up. */
		if (editor->cursor.line > step)
			editor->cursor.line -= step;
		else
			editor->cursor.line = 0;
		new_top = 0;
		if (editor->top > step)
			new_top = editor->top - step;
		scroll_place(editor, new_top);
		break;
	}

	/* The cursor goes to the first character of its new line. */
	vi_cursor_first_nonblank(editor);
}

/* Scrolls the screen by lines with CONTROL-E (up) and CONTROL-Y (down), keeping the cursor on the screen. */
static void
command_scroll_line(
	struct vi_editor *editor,
	int key,
	unsigned long count)
{
	size_t last_line;
	size_t top;
	size_t bottom;

	last_line = editor->buffer.count - 1;

	/* CONTROL-E shows later lines, which needs a last line that is not on the screen yet. */
	if (key == VI_KEY_CONTROL_E) {
		bottom = vi_screen_bottom_for(editor, editor->top);
		if (bottom >= last_line) {
			vi_bell(editor);
			return;
		}

		/* The top moves down, not past the last line; a cursor above the new top goes to it. */
		top = editor->top + (size_t)count;
		if (top > last_line)
			top = last_line;
		scroll_place(editor, top);
		if (editor->cursor.line < top)
			cursor_to_line(editor, top);
		return;
	}

	/* CONTROL-Y shows earlier lines, which needs lines above the screen. */
	if (editor->top == 0 && editor->top_skip == 0) {
		vi_bell(editor);
		return;
	}

	/* The top moves up, not past the first line; a cursor below the new bottom goes to it. */
	top = 0;
	if (editor->top > (size_t)count)
		top = editor->top - (size_t)count;
	scroll_place(editor, top);
	if (editor->cursor.line > editor->bottom)
		cursor_to_line(editor, editor->bottom);
}

/*
 * Runs the z command: puts a line at the top, middle or bottom of the
 * screen, or shows the next or the previous screen, and puts the cursor
 * on the first character of a line.
 *
 * A count before z names the line; a number after it is the new size of
 * the window.
 */
static void
command_z(
	struct vi_editor *editor,
	unsigned long count,
	int has_count)
{
	size_t line;
	size_t cursor_line;
	unsigned long window;
	int has_window;
	int key;
	int status;

	/* The line is the one the count names, or the cursor's. */
	line = editor->cursor.line;
	if (has_count) {
		line = (size_t)count - 1;
		if (line > editor->buffer.count - 1)
			line = editor->buffer.count - 1;
	}

	/* Reads the new window size, when the key is a number, then the key that says where the line goes. */
	key = vi_editor_key(editor);
	window = 0;
	has_window = 0;
	while (key >= '0' && key <= '9') {
		window = window * 10 + (unsigned long)(key - '0');
		if (window > VI_COUNT_LIMIT)
			window = VI_COUNT_LIMIT;
		has_window = 1;
		key = vi_editor_key(editor);
	}

	if (key == VI_KEY_STOP)
		return;

	/* A window size that was typed becomes the window option. */
	if (has_window && window > 0)
		editor->options.window = (long)window;

	/* Places the screen, or rings for a key that places nothing. */
	status = scroll_screen(editor, line, has_count, key, &cursor_line);
	if (status != 0) {
		vi_bell(editor);
		return;
	}

	/* Going to another line leaves the line the cursor was on as the previous context. */
	if (cursor_line != editor->cursor.line)
		vi_context_save(editor);
	editor->cursor.line = cursor_line;
	editor->cursor.offset = 0;
	vi_cursor_first_nonblank(editor);
}

/*
 * Moves the top of the screen the way a z key says, for a line.
 *
 * Returns 0 with the line the cursor goes to, or -1 for a key that is no
 * z key or a screen that cannot be shown.
 */
static int
scroll_screen(
	struct vi_editor *editor,
	size_t line,
	int has_line,
	int key,
	size_t *cursor_line)
{
	struct vi_position saved;
	size_t top;
	size_t bottom;
	size_t target;

	/* The line goes to the top, the middle or the bottom of the screen, or the screens before and after are shown. */
	target = line;
	switch (key) {
	case VI_KEY_RETURN:
	case VI_KEY_NEWLINE:
		top = line;
		break;
	case '.':
		/* The middle: the same place the screen centers a far line at. */
		saved = editor->cursor;
		editor->cursor.line = line;
		editor->cursor.offset = 0;
		vi_screen_center(editor);
		top = editor->top;
		editor->cursor = saved;
		break;
	case '-':
		top = scroll_top_for_bottom(editor, line);
		break;
	case '+':
		/* With a line this is the same as a return; without one the next screen is shown. */
		if (has_line) {
			top = line;
			break;
		}

		bottom = vi_screen_bottom_for(editor, editor->top);
		if (bottom + 1 >= editor->buffer.count)
			return -1;
		top = bottom + 1;
		target = top;
		break;
	case '^':
		/* The screen before the one that starts at the line, or before the one shown. */
		if (has_line) {
			top = 0;
			if (line > 0)
				top = scroll_top_for_bottom(editor, line - 1);
		} else {
			top = 0;
			if (editor->top > 0)
				top = scroll_top_for_bottom(editor, editor->top - 1);
		}

		scroll_place(editor, top);
		*cursor_line = editor->bottom;
		return 0;
	default:
		return -1;
	}

	/* Shows the screen from the top that was found. */
	scroll_place(editor, top);
	*cursor_line = target;

	/* Succeeded. */
	return 0;
}

/* Puts the top of the screen at a line, and notes the last line then shown whole. */
static void
scroll_place(
	struct vi_editor *editor,
	size_t top)
{
	/* The screen starts at the line itself. */
	editor->top = top;
	editor->top_skip = 0;

	/* The last line shown whole is what H, L and the page keys need before the next draw. */
	editor->bottom = vi_screen_bottom_for(editor, top);
}

/* Finds the top of the screen that ends with a line, or the first line when the line is near the start. */
static size_t
scroll_top_for_bottom(
	struct vi_editor *editor,
	size_t last)
{
	size_t top;
	size_t bottom;

	/* Moves the top up while the screen from the line above still holds the line. */
	top = last;
	while (top > 0) {
		bottom = vi_screen_bottom_for(editor, top - 1);
		if (bottom < last)
			break;
		top--;
	}

	/* Succeeded: the top. */
	return top;
}

/* Puts the cursor on a line, on the column it was on. */
static void
cursor_to_line(
	struct vi_editor *editor,
	size_t line)
{
	struct vi_line *old_line;
	struct vi_line *new_line;
	size_t column;

	/* Keeps the screen column of the cursor, as the movements up and down do. */
	old_line = line_at(editor, editor->cursor.line);
	column = vi_text_column(old_line->text, old_line->length, editor->cursor.offset);
	new_line = line_at(editor, line);
	editor->cursor.line = line;
	editor->cursor.offset = vi_text_offset_at_column(new_line->text, new_line->length, column);
}

/* Names a place of the cursor's line with m: a to z, or the previous context with ` or '. */
static void
command_mark(
	struct vi_editor *editor)
{
	int name;

	/* Reads the name. */
	name = vi_editor_key(editor);
	if (name == VI_KEY_STOP)
		return;

	/* Only letters from a to z, and the previous context, can be named. */
	if ((name < 'a' || name > 'z') && name != '`' && name != '\'') {
		vi_bell(editor);
		return;
	}

	/* The mark is the cursor's place. */
	vi_mark_set(editor, name, editor->cursor);
}

/* Opens a new line below the cursor's (o) or above it (O) and inserts there. */
static void
command_open(
	struct vi_editor *editor,
	int above)
{
	struct vi_line *line;
	size_t index;
	size_t columns;
	int error;

	/* The autoindent option gives the new line the indent of the line it is opened from. */
	columns = 0;
	if (editor->options.autoindent) {
		line = line_at(editor, editor->cursor.line);
		columns = vi_indent_columns(line->text, line->length, editor->options.tabstop);
	}

	/* Adds the empty line. */
	index = editor->cursor.line + 1;
	if (above)
		index = editor->cursor.line;
	error = vi_edit(editor, VI_CHANGE_INSERT_LINE, index, 0, "\n", 1);
	if (error != 0) {
		report_error(editor, error);
		return;
	}

	/* Types into the new line, after the indent that was supplied. */
	editor->cursor.line = index;
	editor->cursor.offset = 0;
	if (columns > 0)
		insert_indent(editor, index, columns);
	editor->insert_label = "-- INSERT --";
	insert_mode(editor, 1, columns > 0);
}

/*
 * Leaves the screen for the line mode of ex (Q) and comes back when a
 * command asks for the screen again.
 */
static void
command_ex_mode(
	struct vi_editor *editor)
{
	int error;

	/* The open mode ends; the terminal goes back to the shell's modes while commands are typed a line at a time. */
	editor->open_mode = 0;
	vi_terminal_leave(&editor->terminal);
	editor->ex_mode = 1;
	(void)ex_run(editor);
	editor->ex_mode = 0;

	/* A quit ends the session; the main loop sees it. */
	if (editor->quit)
		return;

	/* Takes the terminal back and draws everything again. */
	error = vi_terminal_enter(&editor->terminal);
	if (error != 0) {
		editor->quit = 1;
		editor->exit_status = 1;
		return;
	}

	vi_terminal_measure(&editor->terminal);
	vi_screen_invalidate(editor);
}

/* Reads a : command line and runs it. */
static void
command_line(
	struct vi_editor *editor)
{
	int accepted;

	/* An abandoned line runs nothing. */
	accepted = vi_read_line(editor, ':');
	if (!accepted)
		return;

	/* Runs the typed command, keeping what it writes. */
	ex_string_free(&editor->output);
	editor->output_count = 0;
	vi_ex_command(editor, editor->input);

	/* Output of more than a line is shown on the screen until a key is typed. */
	show_output(editor);
}

/*
 * Shows the lines a command wrote, when there are several, over the
 * bottom of the screen, and waits for a key.
 *
 * A : typed at the prompt goes on to the next command; any other key goes
 * back to the screen.  One line is the message, which needs no wait.
 */
static void
show_output(
	struct vi_editor *editor)
{
	const char *text;
	const char *end;
	size_t skip;
	size_t shown;
	size_t number;
	size_t length;
	size_t rows;
	size_t row;
	size_t columns;
	int key;

	/* A command that wrote nothing or one line leaves the screen as it is. */
	if (editor->output_count < 2) {
		ex_string_free(&editor->output);
		editor->output_count = 0;
		return;
	}

	/* Shows the last lines that fit above the prompt. */
	rows = (size_t)editor->terminal.rows;
	columns = (size_t)editor->terminal.columns;
	shown = editor->output_count;
	if (shown > rows - 1)
		shown = rows - 1;
	skip = editor->output_count - shown;

	/* Skips the lines that do not fit. */
	text = editor->output.data;
	for (number = 0; number < skip; number++) {
		end = strchr(text, '\n');
		text = end + 1;
	}

	/* Writes each line on its row, cut to the width of the screen. */
	row = rows - 1 - shown;
	for (number = 0; number < shown; number++) {
		end = strchr(text, '\n');
		length = (size_t)(end - text);
		length = vi_text_offset_at_column(text, length, columns - 1);
		vi_terminal_move(&editor->terminal, (int)row, 0);
		vi_terminal_command(&editor->terminal, editor->terminal.clear_line_string);
		vi_terminal_put(&editor->terminal, text, length);
		text = end + 1;
		row++;
	}

	/* The prompt takes the last row. */
	vi_terminal_move(&editor->terminal, (int)row, 0);
	vi_terminal_command(&editor->terminal, editor->terminal.clear_line_string);
	vi_terminal_put(&editor->terminal, "Press RETURN to continue", 24);
	vi_terminal_flush(&editor->terminal);

	/* Waits for the key; the lines are not needed after it. */
	key = wait_return(editor);
	ex_string_free(&editor->output);
	editor->output_count = 0;
	editor->message[0] = '\0';
	vi_screen_invalidate(editor);

	/* A colon goes on to the next command line. */
	if (key == ':')
		editor->pending_key = ':';
}

/* Waits for a key at the prompt that follows output, without drawing the screen over the output. */
static int
wait_return(
	struct vi_editor *editor)
{
	int key;
	int stop;

	/* Reads from the terminal, handling the signals that arrive meanwhile. */
	for (;;) {
		stop = vi_signal_pending(editor);
		if (stop)
			return VI_KEY_STOP;

		key = vi_terminal_read_key(&editor->terminal);
		if (key == VI_KEY_STOP) {
			editor->quit = 1;
			editor->exit_status = 1;
			return VI_KEY_STOP;
		}

		/* A key ends the wait; a signal only makes it look again. */
		if (key >= 0)
			return key;
	}
}

/* Adds a key to the keys of the running command, for the . command. */
static void
record_key(
	struct vi_editor *editor,
	int key)
{
	struct vi_keys *record;

	/* Finds the keys recorded for the running command. */
	record = &editor->record;

	/* Only keys of a recorded command are kept. */
	if (!editor->recording)
		return;

	/* A command with too many keys cannot be repeated. */
	if (record->length >= VI_RECORD_LENGTH) {
		record->overflow = 1;
		return;
	}

	/* Adds the key. */
	record->keys[record->length] = key;
	record->length++;
}

/* Tells whether a key types a character: any byte but the control characters, tab excepted. */
static int
key_is_text(
	int key)
{
	/* The special keys have no byte. */
	if (key > 0xff)
		return 0;

	/* A tab is typed text; the other control characters are commands. */
	if (key == VI_KEY_TAB)
		return 1;
	if (key < 0x20)
		return 0;

	/* Any other byte is text, a UTF-8 byte included. */
	return 1;
}

/* Tells whether a key ends typing: ESC, CONTROL-C, or the editor stopping. */
static int
key_ends_input(
	int key)
{
	/* The keys that end insert mode and the bottom line. */
	if (key == VI_KEY_ESCAPE)
		return 1;
	if (key == VI_KEY_CONTROL_C)
		return 1;
	if (key == VI_KEY_STOP)
		return 1;

	/* Any other key goes on. */
	return 0;
}

/* Tells whether the character at a position is the last of its word on the line. */
static int
word_ends_at(
	struct vi_editor *editor,
	struct vi_position position,
	int big)
{
	struct vi_position next;
	enum char_class class;
	enum char_class next_class;
	int status;

	/* The next character must exist, be on the same line, and be of the same class. */
	class = class_at(editor, position, big);
	next = position;
	status = step_forward(editor, &next);
	if (status != 0)
		return 1;
	if (next.line != position.line)
		return 1;
	next_class = class_at(editor, next, big);
	if (next_class != class)
		return 1;

	/* The word goes on past the position. */
	return 0;
}

/* Tells why an edit could not be made. */
static void
report_error(
	struct vi_editor *editor,
	int error)
{
	/* A file grown past the limit, or memory run out. */
	if (error == EFBIG)
		vi_message(editor, "File too large");
	else
		vi_message(editor, "Out of memory");
}

/*
 * Puts the text typed since insert mode began in count - 1 more times
 * after it.  Only text typed on one line, after the last movement, is
 * repeated; anything else is left as typed.
 */
static void
insert_repeat(
	struct vi_editor *editor,
	unsigned long count)
{
	struct vi_line *line;
	struct vi_position start;
	size_t length;
	size_t index;
	char *block;
	int error;

	/* Finds where the typed text began. */
	start = editor->insert_start;

	/* The typed text must be on the cursor's line, before the cursor. */
	if (start.line != editor->cursor.line)
		return;
	if (start.offset >= editor->cursor.offset)
		return;

	/* Copies the typed text count - 1 times, within the file size limit. */
	line = line_at(editor, editor->cursor.line);
	length = editor->cursor.offset - start.offset;
	count--;
	if (length > VI_FILE_SIZE_LIMIT / count) {
		report_error(editor, EFBIG);
		return;
	}

	/* Allocates the block of copies. */
	block = malloc(length * (size_t)count + 1);
	if (block == NULL) {
		report_error(editor, ENOMEM);
		return;
	}

	/* Fills the block with the copies. */
	for (index = 0; index < (size_t)count; index++)
		memcpy(block + index * length, line->text + start.offset, length);

	/* Puts the copies in after the typed text. */
	error = vi_edit(editor, VI_CHANGE_INSERT_TEXT, editor->cursor.line, editor->cursor.offset, block, length * (size_t)count);
	free(block);
	if (error != 0) {
		report_error(editor, error);
		return;
	}

	/* The cursor goes after the copies. */
	editor->cursor.offset += length * (size_t)count;
}

/*
 * Counts the bytes of blanks a line starts with.
 */
size_t
vi_indent_bytes(
	const char *text,
	size_t length)
{
	size_t index;

	/* A blank is a space or a tab. */
	index = 0;
	while (index < length && (text[index] == ' ' || text[index] == '\t'))
		index++;

	/* How many. */
	return index;
}

/*
 * Counts the columns the blanks a line starts with take, where a tab
 * reaches the next multiple of the tab stop.
 */
size_t
vi_indent_columns(
	const char *text,
	size_t length,
	long tabstop)
{
	size_t index;
	size_t columns;
	size_t stop;

	/* A tab stop is a positive number. */
	stop = 8;
	if (tabstop > 0)
		stop = (size_t)tabstop;

	/* Adds the width of each leading blank. */
	columns = 0;
	for (index = 0; index < length; index++) {
		if (text[index] == ' ')
			columns++;
		else if (text[index] == '\t')
			columns += stop - columns % stop;
		else
			break;
	}

	/* The columns. */
	return columns;
}

/*
 * Writes the blanks that make up an indent of some columns: as many tabs
 * as fit, then spaces.  Returns how many bytes were written (at most
 * size - 1; the text is ended by a NUL).
 */
size_t
vi_indent_text(
	char *out,
	size_t size,
	size_t columns,
	long tabstop)
{
	size_t stop;
	size_t used;

	/* A tab stop is a positive number. */
	stop = 8;
	if (tabstop > 0)
		stop = (size_t)tabstop;

	/* Tabs first, then the spaces that are left. */
	used = 0;
	while (columns >= stop && used + 1 < size) {
		out[used] = '\t';
		used++;
		columns -= stop;
	}

	while (columns > 0 && used + 1 < size) {
		out[used] = ' ';
		used++;
		columns--;
	}

	/* Ends the text. */
	if (size > 0)
		out[used] = '\0';

	/* The bytes written. */
	return used;
}

/*
 * Gives the indent after one CONTROL-D takes off: it goes back to the
 * previous multiple of the shiftwidth.
 */
size_t
vi_indent_decrease(
	size_t columns,
	long shiftwidth)
{
	size_t width;
	size_t part;

	/* A shiftwidth of nothing changes nothing. */
	if (shiftwidth <= 0)
		return columns;
	width = (size_t)shiftwidth;

	/* Nothing is left of no indent. */
	if (columns == 0)
		return 0;

	/* To the multiple below, or one whole shiftwidth when already on one. */
	part = columns % width;
	if (part == 0)
		part = width;
	if (part > columns)
		return 0;

	/* The new indent. */
	return columns - part;
}

/*
 * Makes the screen the open mode: the line the cursor is on, shown on the
 * last row of the terminal.
 */
void
vi_open_enter(
	struct vi_editor *editor)
{
	/* The screen draws only the one line from now on. */
	editor->open_mode = 1;
	vi_screen_invalidate(editor);

	/* Line mode hands over to the screen editor, as the visual command does. */
	if (editor->ex_mode)
		editor->ex_visual = 1;
}

/* Tells whether a key is a byte of a word: a letter, a digit, an underscore, or part of a UTF-8 character. */
static int
is_word_key(
	int byte)
{
	/* The keys without a byte of their own are no part of a word. */
	if (byte > 0xff)
		return 0;

	/* Letters and digits. */
	if (byte >= 'a' && byte <= 'z')
		return 1;
	if (byte >= 'A' && byte <= 'Z')
		return 1;
	if (byte >= '0' && byte <= '9')
		return 1;

	/* The underscore and the bytes of a UTF-8 character. */
	if (byte == '_' || byte >= 0x80)
		return 1;

	/* Anything else ends a word. */
	return 0;
}

/*
 * Puts an abbreviation in place of the word before the cursor when the
 * word was typed in this insertion and an abbreviation stands for it.
 */
static void
expand_abbreviation(
	struct vi_editor *editor)
{
	struct vi_line *line;
	const char *replacement;
	size_t replacement_length;
	size_t start;
	size_t end;
	size_t previous;
	int error;

	/* Nothing to do without abbreviations. */
	if (editor->abbreviation_count == 0)
		return;

	/* Finds the word that ends at the cursor. */
	line = line_at(editor, editor->cursor.line);
	end = editor->cursor.offset;
	start = end;
	while (start > 0) {
		previous = vi_text_previous(line->text, line->length, start);
		if (!is_word_key((unsigned char)line->text[previous]))
			break;
		start = previous;
	}

	if (start == end)
		return;

	/* A word that began before what was typed is not abbreviated. */
	if (editor->cursor.line == editor->insert_start.line && start < editor->insert_start.offset)
		return;

	/* Looks the word up. */
	replacement = ex_abbreviation_lookup(editor, line->text + start, end - start, &replacement_length);
	if (replacement == NULL)
		return;

	/* Replaces the word. */
	error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, start, "", end - start);
	if (error == 0)
		error = vi_edit(editor, VI_CHANGE_INSERT_TEXT, editor->cursor.line, start, replacement, replacement_length);
	if (error != 0) {
		report_error(editor, error);
		return;
	}

	editor->cursor.offset = start + replacement_length;
	editor->indent_active = 0;
}

/* Puts an indent of some columns at the start of a line and the cursor after it. */
static void
insert_indent(
	struct vi_editor *editor,
	size_t line,
	size_t columns)
{
	char indent[512];
	size_t used;
	int error;

	/* Writes the blanks. */
	used = vi_indent_text(indent, sizeof(indent), columns, editor->options.tabstop);
	if (used == 0)
		return;

	/* Puts them in. */
	error = vi_edit(editor, VI_CHANGE_INSERT_TEXT, line, 0, indent, used);
	if (error != 0) {
		report_error(editor, error);
		return;
	}

	/* The cursor is after the indent, which counts as supplied until something is typed. */
	editor->cursor.line = line;
	editor->cursor.offset = used;
	editor->indent_active = 1;
}

/*
 * Takes the indent off a line that autoindent gave and nothing was typed
 * after: the line is left empty.
 */
static void
remove_supplied_indent(
	struct vi_editor *editor)
{
	struct vi_line *line;
	size_t length;
	int error;

	/* Only an indent that nothing followed is taken back. */
	if (!editor->indent_active)
		return;
	editor->indent_active = 0;
	line = line_at(editor, editor->cursor.line);
	length = line->length;
	if (length == 0 || vi_indent_bytes(line->text, length) != length)
		return;

	/* Empties the line. */
	error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, 0, "", length);
	if (error != 0) {
		report_error(editor, error);
		return;
	}

	editor->cursor.offset = 0;
}

/*
 * Splits the line at the cursor for RETURN in insert mode; with
 * autoindent the new line starts with the indent of the line it came from.
 *
 * Returns 0 or an error number.
 */
static int
insert_newline(
	struct vi_editor *editor)
{
	struct vi_line *line;
	size_t columns;
	size_t blanks;
	int error;

	/* The indent of the new line is the one the line has before the cursor. */
	columns = 0;
	if (editor->options.autoindent) {
		line = line_at(editor, editor->cursor.line);
		blanks = vi_indent_bytes(line->text, line->length);
		if (blanks > editor->cursor.offset)
			blanks = editor->cursor.offset;
		columns = vi_indent_columns(line->text, blanks, editor->options.tabstop);
		if (editor->indent_restore) {
			columns = editor->indent_restore_columns;
			editor->indent_restore = 0;
		}
	}

	/* A line that holds only the indent autoindent gave loses it. */
	remove_supplied_indent(editor);

	/* Splits the line at the cursor. */
	error = vi_edit(editor, VI_CHANGE_SPLIT_LINE, editor->cursor.line, editor->cursor.offset, "", 0);
	if (error != 0)
		return error;
	editor->cursor.line++;
	editor->cursor.offset = 0;
	editor->indent_active = 0;

	/* The new line starts with the indent. */
	if (columns > 0)
		insert_indent(editor, editor->cursor.line, columns);

	/* Succeeded. */
	return 0;
}

/*
 * Does CONTROL-D in insert mode with autoindent: takes one shiftwidth off
 * the indent before the cursor; after a 0 it takes off all the indent, and
 * after a ^ all the indent of this line only.
 *
 * Returns 0 or an error number.
 */
static int
insert_control_d(
	struct vi_editor *editor)
{
	struct vi_line *line;
	char indent[512];
	size_t offset;
	size_t blanks;
	size_t columns;
	size_t used;
	int caret;
	int error;

	/* Without autoindent the key does nothing. */
	if (!editor->options.autoindent) {
		vi_bell(editor);
		return 0;
	}

	/* A 0 or a ^ right after the indent before the cursor asks to take it all off. */
	line = line_at(editor, editor->cursor.line);
	offset = editor->cursor.offset;
	blanks = vi_indent_bytes(line->text, line->length);
	if (offset >= 1 && offset - 1 == blanks && (line->text[offset - 1] == '0' || line->text[offset - 1] == '^')) {
		caret = line->text[offset - 1] == '^';
		columns = vi_indent_columns(line->text, blanks, editor->options.tabstop);
		error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, 0, "", offset);
		if (error != 0)
			return error;
		editor->cursor.offset = 0;
		editor->indent_active = 1;
		if (caret) {
			editor->indent_restore = 1;
			editor->indent_restore_columns = columns;
		}

		return 0;
	}

	/* Only blanks may come before the cursor. */
	if (offset == 0 || offset > blanks) {
		vi_bell(editor);
		return 0;
	}

	/* Takes one shiftwidth off. */
	columns = vi_indent_columns(line->text, offset, editor->options.tabstop);
	columns = vi_indent_decrease(columns, editor->options.shiftwidth);
	used = vi_indent_text(indent, sizeof(indent), columns, editor->options.tabstop);
	error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, 0, "", offset);
	if (error != 0)
		return error;
	if (used > 0) {
		error = vi_edit(editor, VI_CHANGE_INSERT_TEXT, editor->cursor.line, 0, indent, used);
		if (error != 0)
			return error;
	}

	editor->cursor.offset = used;
	editor->indent_active = 1;

	/* Succeeded. */
	return 0;
}

/*
 * Shows the partner of the bracket just typed: the cursor goes to the
 * matching opening bracket for a second (a key typed ends the wait), then
 * returns.  A bracket with no partner rings the bell.
 */
static void
show_match(
	struct vi_editor *editor,
	int closing)
{
#ifdef _WIN32
	UNUSED_PARAMETER(editor);
	UNUSED_PARAMETER(closing);
#else
	struct pollfd entry;
	struct vi_position saved;
	struct vi_position found;
	const struct vi_line *line;
	size_t line_index;
	size_t offset;
	long depth;
	int opening;
	int pending;

	/* The bracket that opens what the typed one closes. */
	opening = '(';
	if (closing == ']')
		opening = '[';
	else if (closing == '}')
		opening = '{';

	/* Looks back from the bracket just typed, counting the pairs between. */
	depth = 1;
	found.line = 0;
	found.offset = 0;
	line_index = editor->cursor.line;
	offset = editor->cursor.offset - 1;
	for (;;) {
		line = &editor->buffer.lines[line_index];
		while (offset > 0) {
			offset--;
			if (line->text[offset] == closing) {
				depth++;
			} else if (line->text[offset] == opening) {
				depth--;
				if (depth == 0) {
					found.line = line_index;
					found.offset = offset;
					break;
				}
			}
		}

		if (depth == 0 || line_index == 0)
			break;
		line_index--;
		offset = editor->buffer.lines[line_index].length;
	}

	/* No partner. */
	if (depth != 0) {
		vi_bell(editor);
		return;
	}

	/* Typed-ahead keys or a replay do not wait for the show. */
	pending = vi_terminal_input_pending(&editor->terminal);
	if (pending || editor->replay.position < editor->replay.length)
		return;

	/* The cursor rests on the partner for a second, or until a key is typed. */
	saved = editor->cursor;
	editor->cursor = found;
	vi_screen_update(editor);
	memset(&entry, 0, sizeof(entry));
	entry.fd = editor->terminal.input;
	entry.events = POLLIN;
	(void)poll(&entry, 1, 1000);
	editor->cursor = saved;
#endif
}

/*
 * Breaks the line at the last blank before the word being typed when the
 * word reaches past the margin the wrapmargin option leaves at the right
 * edge of the screen.
 */
static void
wrap_line(
	struct vi_editor *editor)
{
	struct vi_line *line;
	size_t column;
	size_t limit;
	size_t word_start;
	size_t run_start;
	size_t columns;
	size_t after;
	int error;

	/* The margin only counts on a screen of known width. */
	if (editor->terminal.columns <= editor->options.wrapmargin)
		return;
	limit = (size_t)editor->terminal.columns - (size_t)editor->options.wrapmargin;

	/* The typed character must end past the limit. */
	line = line_at(editor, editor->cursor.line);
	column = vi_text_column(line->text, line->length, editor->cursor.offset);
	if (column <= limit)
		return;

	/* The word being typed starts after the last blank before the cursor. */
	word_start = editor->cursor.offset;
	while (word_start > 0 && line->text[word_start - 1] != ' ' && line->text[word_start - 1] != '\t')
		word_start--;
	if (word_start == 0)
		return;

	/* The blanks before the word are taken out; nothing but an indent before them means no place to break. */
	run_start = word_start;
	while (run_start > 0 && (line->text[run_start - 1] == ' ' || line->text[run_start - 1] == '\t'))
		run_start--;
	if (run_start == 0)
		return;

	/* The new line gets the indent of this one when autoindent is on. */
	columns = 0;
	if (editor->options.autoindent)
		columns = vi_indent_columns(line->text, line->length, editor->options.tabstop);
	after = editor->cursor.offset - word_start;

	/* Removes the blanks and splits the line there. */
	error = vi_edit(editor, VI_CHANGE_DELETE_TEXT, editor->cursor.line, run_start, "", word_start - run_start);
	if (error == 0)
		error = vi_edit(editor, VI_CHANGE_SPLIT_LINE, editor->cursor.line, run_start, "", 0);
	if (error != 0) {
		report_error(editor, error);
		return;
	}

	editor->cursor.line++;
	editor->cursor.offset = after;
	if (columns > 0) {
		insert_indent(editor, editor->cursor.line, columns);
		editor->cursor.offset = after + (editor->cursor.offset);
		editor->indent_active = 0;
	}
}
