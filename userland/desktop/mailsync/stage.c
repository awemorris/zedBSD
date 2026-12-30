/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The record of how far a send has come (stage.h): k/send/<uuid> in an
 * account's table.  mailsync, which sends, writes it (send.c); Mail reads it
 * to say in the Outbox what became of a message.
 */

#include "userland/desktop/mailsync/stage.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The key of a send's record. */
#define SEND_PREFIX		"k/send/"

/*
 * The words the stages are written with, indexed by MAIL_STAGE_*.
 * MAIL_STAGE_NONE is not written, so its place is empty.  Constant.
 */
static const char *const stage_words[] = {
	NULL,
	"draft",
	"send",
	"sent"
};

static int stage_parse(struct mj_value *root, struct mail_stage *stage);
static int stage_number(struct mj_value *root, const char *name, int64_t lowest, int64_t highest, int64_t *number);

/*
 * Releases what a stage owns and leaves it empty.
 */
void
mail_stage_clear(
	struct mail_stage *stage)
{
	/* Only the draft's id is owned. */
	if (stage == NULL)
		return;
	free(stage->draft);
	memset(stage, 0, sizeof(*stage));
}

/*
 * Reads the record of a send.  ENOENT when there is none; EINVAL or ENOTSUP
 * when it is there but cannot be read.  The stage is empty on failure.
 */
int
mail_stage_read(
	struct ol_db *db,
	const char *uuid,
	struct mail_stage *stage)
{
	struct mj_value *root;
	char key[MAIL_STAGE_KEY_ROOM];
	void *value;
	size_t length;
	int error;

	/* Leaves the stage empty until it is read. */
	if (stage == NULL)
		return EINVAL;
	memset(stage, 0, sizeof(*stage));
	if (db == NULL)
		return EINVAL;
	error = mail_stage_key(uuid, key);
	if (error != 0)
		return error;

	/* Takes the record. */
	value = NULL;
	length = 0U;
	error = ol_db_get(db, key, &value, &length);
	if (error != 0)
		return error;

	/* Parses it; one that cannot be parsed is damaged. */
	root = NULL;
	error = ol_json_parse(value, length, &root);
	free(value);
	if (error == EMSGSIZE)
		error = EINVAL;
	if (error != 0)
		return error;

	/* Reads its fields. */
	error = stage_parse(root, stage);
	mj_free(root);
	if (error != 0) {
		mail_stage_clear(stage);
		return error;
	}

	/* Succeeded: the caller owns the draft's id. */
	return 0;
}

/*
 * Makes the key of a send's record.  EINVAL for what is not a uuid.
 */
int
mail_stage_key(
	const char *uuid,
	char key[MAIL_STAGE_KEY_ROOM])
{
	int shaped;

	/* Only a uuid goes into a key. */
	shaped = mail_stage_uuid_shaped(uuid);
	if (shaped == 0)
		return EINVAL;
	(void)snprintf(key, MAIL_STAGE_KEY_ROOM, SEND_PREFIX "%s", uuid);

	/* Succeeded: the key. */
	return 0;
}

/*
 * Gives the word a stage is written with; NULL for MAIL_STAGE_NONE, which is
 * not written, and for what is no stage.
 */
const char *
mail_stage_word(
	unsigned stage)
{
	/* The table of the words ends with the last stage. */
	if (stage > MAIL_STAGE_SENT)
		return NULL;

	/* Succeeded: the word. */
	return stage_words[stage];
}

/*
 * Tells whether a text has the shape of a uuid.
 */
int
mail_stage_uuid_shaped(
	const char *text)
{
	size_t length;
	size_t span;

	/* 36 letters of a uuid and nothing else. */
	if (text == NULL)
		return 0;
	length = strlen(text);
	if (length != 36U)
		return 0;
	span = strspn(text, "0123456789abcdefABCDEF-");
	if (span != length)
		return 0;

	/* Succeeded: shaped like one. */
	return 1;
}

/* Reads the fields of a send's record; EINVAL or ENOTSUP for what is not one. */
static int
stage_parse(
	struct mj_value *root,
	struct mail_stage *stage)
{
	struct mj_value *member;
	int64_t number;
	unsigned at;
	int compare;
	int error;

	/* Checks the shape and the version. */
	if (root->type != MJ_OBJECT)
		return EINVAL;
	number = 0;
	error = stage_number(root, "v", 1, INT64_MAX, &number);
	if (error != 0 || number == 0)
		return EINVAL;
	if (number > MAIL_STAGE_VERSION)
		return ENOTSUP;

	/* The stage is one of the words, or not there. */
	member = mj_get(root, "stage");
	if (member != NULL) {
		if (member->type != MJ_STRING)
			return EINVAL;
		for (at = MAIL_STAGE_DRAFT; at <= MAIL_STAGE_SENT; at++) {
			compare = strcmp(member->text, stage_words[at]);
			if (compare == 0)
				stage->stage = at;
		}
		if (stage->stage == MAIL_STAGE_NONE)
			return EINVAL;
	}

	/* The draft's id. */
	member = mj_get(root, "draft");
	if (member != NULL) {
		if (member->type != MJ_STRING)
			return EINVAL;
		stage->draft = strdup(member->text);
		if (stage->draft == NULL)
			return ENOMEM;
	}

	/* The numbers, each 0 when absent. */
	number = 0;
	error = stage_number(root, "attached", 0, UINT32_MAX, &number);
	if (error != 0)
		return error;
	stage->attached = (unsigned)number;
	number = 0;
	error = stage_number(root, "since", INT64_MIN, INT64_MAX, &number);
	if (error != 0)
		return error;
	stage->since = number;
	number = 0;
	error = stage_number(root, "maybe", 0, 1, &number);
	if (error != 0)
		return error;
	stage->maybe = (int)number;
	number = 0;
	error = stage_number(root, "told", 0, 1, &number);
	if (error != 0)
		return error;
	stage->told = (int)number;
	number = 0;
	error = stage_number(root, "copies", 0, UINT32_MAX, &number);
	if (error != 0)
		return error;
	stage->copies = (unsigned)number;

	/* Succeeded: the stage is read. */
	return 0;
}

/* Reads a number within its limits; *number is left as it was when absent. */
static int
stage_number(
	struct mj_value *root,
	const char *name,
	int64_t lowest,
	int64_t highest,
	int64_t *number)
{
	struct mj_value *member;
	int64_t told;
	int error;

	/* An absent member leaves the number. */
	member = mj_get(root, name);
	if (member == NULL)
		return 0;

	/* It must be a number within its limits. */
	if (member->type != MJ_NUMBER)
		return EINVAL;
	error = ol_json_integer(root, name, &told);
	if (error != 0 || told < lowest || told > highest)
		return EINVAL;

	/* Succeeded: the number. */
	*number = told;
	return 0;
}
