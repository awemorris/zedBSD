/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The buffers of vi: the unnamed one, the letters a to z, the numbered
 * ones 1 to 9, and the text the @ command feeds back as keys.
 */

#include "userland/base/vi/vi.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most nested @ commands one typed command may start. */
#define EXECUTE_DEPTH_LIMIT 1000U

static int register_copy(struct vi_register *target, const struct vi_register *source);
static void register_release(struct vi_register *target);
static int register_append(struct vi_register *target, const struct vi_register *added);
static struct vi_register *register_find(struct vi_editor *editor, int name);

/*
 * Keeps the text of a delete, a change or a yank in the buffer a name
 * asks for, and in the unnamed buffer.
 *
 * The caller gives the copy up: this function owns its text from here on.
 * Name 0 is the unnamed buffer alone, a to z replace a buffer, A to Z add
 * to the buffer of the lower-case letter, and 1 to 9 replace a numbered
 * buffer.  numbered_shift sends the numbered buffers on by one first (9 is
 * lost) and puts the text in 1, as a delete of several lines does; it is
 * ignored when a numbered buffer is named.  Returns 0, EINVAL for another
 * name, or ENOMEM.
 */
int
vi_register_store(
	struct vi_editor *editor,
	int name,
	struct vi_register *copy,
	int numbered_shift)
{
	struct vi_register *target;
	size_t index;
	int error;

	/* Only these names hold text. */
	target = NULL;
	if (name != 0)
		target = register_find(editor, name);

	/* Any other name is refused. */
	if (name != 0 && target == NULL) {
		register_release(copy);
		return EINVAL;
	}

	/* A numbered buffer that is named is written as it is, without a shift. */
	if (name >= '1' && name <= '9')
		numbered_shift = 0;

	/* The numbered buffers move on, and the first takes the text. */
	if (numbered_shift) {
		register_release(&editor->numbered[8]);
		for (index = 8; index > 0; index--)
			editor->numbered[index] = editor->numbered[index - 1];

		/* The first is free now, and takes a copy. */
		memset(&editor->numbered[0], 0, sizeof(editor->numbered[0]));
		error = register_copy(&editor->numbered[0], copy);
		if (error != 0) {
			register_release(copy);
			return error;
		}
	}

	/* The buffer that was named takes the text, or has it added. */
	if (target != NULL) {
		if (name >= 'A' && name <= 'Z')
			error = register_append(target, copy);
		else
			error = register_copy(target, copy);

		/* A buffer that could not take the text gives up. */
		if (error != 0) {
			register_release(copy);
			return error;
		}
	}

	/* The unnamed buffer holds what this command took. */
	register_release(&editor->unnamed);
	editor->unnamed = *copy;

	/* Succeeded. */
	return 0;
}

/*
 * Gives the text a name stands for: the unnamed buffer for 0, a lower-case
 * or upper-case letter for the buffer of that letter, a digit for a
 * numbered buffer.  Returns NULL for a buffer with no text and for a
 * name that is none.
 */
const struct vi_register *
vi_register_get(
	struct vi_editor *editor,
	int name)
{
	struct vi_register *found;

	/* No name is the unnamed buffer. */
	if (name == 0)
		found = &editor->unnamed;
	else
		found = register_find(editor, name);

	/* A buffer with no text is not there. */
	if (found == NULL || found->text == NULL || found->length == 0)
		return NULL;

	/* Succeeded. */
	return found;
}

/* Releases every buffer, and the keys the @ command still holds. */
void
vi_registers_free(
	struct vi_editor *editor)
{
	size_t index;

	/* The unnamed buffer, then the others. */
	register_release(&editor->unnamed);
	for (index = 0; index < 26; index++) {
		register_release(&editor->named[index]);
	}

	/* The numbered ones. */
	for (index = 0; index < 9; index++) {
		register_release(&editor->numbered[index]);
	}

	/* The keys of @ that are still to come. */
	vi_execute_drop(editor);
}

/*
 * Makes the text of a buffer the keys that come next, as if they were typed
 * after a count: @ followed by the name of the buffer.
 *
 * The keys go in front of those a previous @ left, so that a buffer which
 * runs another continues with what was left of the first when it is done.
 * Returns 0, or -1 when the buffer has no text, the @ commands are nested
 * too deeply or memory ran out (a message tells which).
 */
int
vi_execute_start(
	struct vi_editor *editor,
	int name,
	unsigned long count,
	int has_count)
{
	const struct vi_register *source;
	char digits[24];
	char *text;
	size_t left;
	size_t size;
	size_t used;
	int length;
	int shown;

	/* A buffer without text has nothing to run. */
	source = vi_register_get(editor, name);
	if (source == NULL) {
		shown = name;
		if (name >= 'A' && name <= 'Z')
			shown = name - 'A' + 'a';

		/* Says which buffer. */
		(void)snprintf(editor->message, sizeof(editor->message), "Buffer %c is empty", shown);
		return -1;
	}

	/* Buffers that run each other stop at a depth. */
	if (editor->execute_depth >= EXECUTE_DEPTH_LIMIT) {
		vi_message(editor, "@ nested too deeply");
		return -1;
	}

	/* The count goes in front of the text, as if it were typed before it. */
	length = 0;
	if (has_count) {
		length = snprintf(digits, sizeof(digits), "%lu", count);
		if (length < 0)
			length = 0;
	}

	/* The new text, then what is left of the older one. */
	left = editor->execute_length - editor->execute_position;
	size = (size_t)length + source->length + left;
	text = malloc(size + 1);
	if (text == NULL) {
		vi_message(editor, "Out of memory");
		return -1;
	}

	/* The count, then the buffer's text. */
	used = 0;
	memcpy(text + used, digits, (size_t)length);
	used += (size_t)length;
	memcpy(text + used, source->text, source->length);
	used += source->length;

	/* Then what was left of the older text. */
	if (left > 0) {
		memcpy(text + used, editor->execute_text + editor->execute_position, left);
		used += left;
	}

	/* Ends the text with a NUL. */
	text[used] = '\0';

	/* The new text replaces the old. */
	free(editor->execute_text);
	editor->execute_text = text;
	editor->execute_length = used;
	editor->execute_position = 0;
	editor->execute_depth++;

	/* @@ runs this buffer again; the lower-case letter names it. */
	if (name >= 'A' && name <= 'Z')
		editor->execute_last = name - 'A' + 'a';
	else
		editor->execute_last = name;

	/* Succeeded. */
	return 0;
}

/*
 * Gives the next key the @ command left, or -1 when none is left.
 */
int
vi_execute_key(
	struct vi_editor *editor)
{
	int key;

	/* Nothing is left. */
	if (editor->execute_position >= editor->execute_length)
		return -1;

	/* One byte is one key. */
	key = (unsigned char)editor->execute_text[editor->execute_position];
	editor->execute_position++;

	/* The text is let go when it has all been read. */
	if (editor->execute_position >= editor->execute_length)
		vi_execute_drop(editor);

	/* Succeeded: the key. */
	return key;
}

/*
 * Throws away the keys the @ command left, as an error does.
 */
void
vi_execute_drop(
	struct vi_editor *editor)
{
	free(editor->execute_text);
	editor->execute_text = NULL;
	editor->execute_length = 0;
	editor->execute_position = 0;
}

/*
 * Tells whether keys of the @ command are still waiting.
 */
int
vi_execute_pending(
	const struct vi_editor *editor)
{
	return editor->execute_position < editor->execute_length;
}

/* Gives a buffer a copy of the text of another, dropping what it held. Returns 0, or ENOMEM. */
static int
register_copy(
	struct vi_register *target,
	const struct vi_register *source)
{
	char *text;

	/* Copies the text, with a NUL after it. */
	text = malloc(source->length + 1);
	if (text == NULL)
		return ENOMEM;

	/* The text, then the NUL. */
	if (source->length > 0)
		memcpy(text, source->text, source->length);

	/* Ends the text with a NUL. */
	text[source->length] = '\0';

	/* The old text goes. */
	free(target->text);
	target->text = text;
	target->length = source->length;
	target->linewise = source->linewise;

	/* Succeeded. */
	return 0;
}

/* Frees the text of a buffer and leaves it empty. */
static void
register_release(
	struct vi_register *target)
{
	free(target->text);
	memset(target, 0, sizeof(*target));
}

/*
 * Adds text to a buffer.
 *
 * Added lines make the whole text line-wise.  A buffer with no text is
 * replaced.  Otherwise a newline is put between the old text and the new
 * where either side is not whole lines, so that the buffer grows by at
 * least one line.  Returns 0, or ENOMEM.
 */
static int
register_append(
	struct vi_register *target,
	const struct vi_register *added)
{
	char *text;
	size_t size;
	size_t used;
	int old_newline;
	int new_newline;
	int linewise;

	/* A buffer with no text is replaced. */
	if (target->text == NULL || target->length == 0)
		return register_copy(target, added);

	/* A newline goes between a character-wise old text and the new text; one goes after a character-wise new text added to lines. */
	old_newline = !target->linewise;
	new_newline = !added->linewise && target->linewise;

	/* The result is made of lines when either part is. */
	linewise = target->linewise || added->linewise;

	/* Builds the new text. */
	size = target->length + (size_t)old_newline + added->length + (size_t)new_newline;
	text = malloc(size + 1);
	if (text == NULL)
		return ENOMEM;

	/* The old text, a newline when it asks for one, the added text, and its newline. */
	used = 0;
	memcpy(text + used, target->text, target->length);
	used += target->length;
	if (old_newline) {
		text[used] = '\n';
		used++;
	}

	/* The added text. */
	memcpy(text + used, added->text, added->length);
	used += added->length;
	if (new_newline) {
		text[used] = '\n';
		used++;
	}

	/* Ends the text with a NUL. */
	text[used] = '\0';

	/* The old text goes. */
	free(target->text);
	target->text = text;
	target->length = used;
	target->linewise = linewise;

	/* Succeeded. */
	return 0;
}

/* Finds the buffer a name stands for, or NULL for a name that is none. */
static struct vi_register *
register_find(
	struct vi_editor *editor,
	int name)
{
	/* The letters name the buffers a to z, in either case. */
	if (name >= 'a' && name <= 'z')
		return &editor->named[name - 'a'];

	/* A capital letter names the buffer of its lower-case letter. */
	if (name >= 'A' && name <= 'Z')
		return &editor->named[name - 'A'];

	/* The digits 1 to 9 name the numbered buffers. */
	if (name >= '1' && name <= '9')
		return &editor->numbered[name - '1'];

	/* Nothing else is a name. */
	return NULL;
}
