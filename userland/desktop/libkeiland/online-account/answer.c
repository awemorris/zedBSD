/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Makes the answers of <keiland/keiland_online_account.h> out of the daemon's
 * frames.
 *
 * The frame has been passed by acp_check, so every known item has the type
 * and the limit of its tag and appears once; what is checked here is that the
 * frame is a possible answer to the request it names.  An answer is one
 * allocation: the block, then the strings.  Each string takes no more room
 * than its item took in the frame, so the body's length is room enough.
 */

#include "answer.h"

#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static struct keiui_online_block *block_new(size_t room, uint32_t request, unsigned kind, unsigned result);
static const char *keep(char **cursor, const struct acp_item *item);
static int find(const void *body, size_t length, uint16_t tag, struct acp_item *item);
static uint32_t number_of(const void *body, size_t length, uint16_t tag);
static int read_accounts(struct keiui_online_block *block, char **cursor, const void *body, size_t length);
static void read_account(struct kl_online_account *account, char **cursor, const void *body, size_t length);
static void read_token(struct keiui_online_block *block, char **cursor, const void *body, size_t length);
static void read_open(struct keiui_online_block *block, char **cursor, const void *body, size_t length);
static void read_end(struct keiui_online_block *block, char **cursor, const void *body, size_t length);

/*
 * Makes an answer the library gives by itself.
 */
struct keiui_online_block *
keiui_online_answer_make(
	uint32_t request,
	unsigned kind,
	unsigned result)
{
	struct keiui_online_block *block;

	/* A block without strings. */
	block = block_new(0, request, kind, result);
	if (block == NULL)
		return NULL;

	/* Succeeded: the answer says only how the request ended. */
	return block;
}

/*
 * Turns one frame of the daemon into an answer to a request.
 */
int
keiui_online_answer_read(
	uint16_t op,
	uint16_t asked,
	uint32_t request,
	const void *body,
	size_t length,
	struct keiui_online_block **block)
{
	struct keiui_online_block *made;
	struct acp_item item;
	char *cursor;
	uint32_t result;
	unsigned kind;
	int matches;
	int found;
	int error;

	/* Nothing made yet. */
	*block = NULL;

	/* The kind the request is answered in; OPEN is a kind of its own. */
	kind = keiui_online_answer_kind(asked);
	result = KL_ONLINE_OK;

	/* Which frame answers which request. */
	matches = 0;
	switch (op) {
	case ACP_OP_ACCOUNTS:
		if (asked == ACP_OP_LIST)
			matches = 1;
		break;
	case ACP_OP_SECRET:
		/* The answer with ERRNO is a named secret, which no request here asks for. */
		found = find(body, length, ACP_TAG_ERRNO, &item);
		if (asked == ACP_OP_TOKEN && !found)
			matches = 1;
		break;
	case ACP_OP_OPEN:
		if (asked == ACP_OP_SIGN_IN) {
			matches = 1;
			kind = KL_ONLINE_ANSWER_OPEN;
		}

		break;
	case ACP_OP_END:
		result = number_of(body, length, ACP_TAG_RESULT);
		matches = 1;

		/* A list and a token that went well are answered in their own frames. */
		if ((asked == ACP_OP_LIST || asked == ACP_OP_TOKEN) && result == KL_ONLINE_OK)
			matches = 0;
		break;
	default:
		break;
	}

	/* A frame that does not fit the request breaks the connection. */
	if (!matches)
		return EPROTO;

	/* The answer with room for every string of the frame. */
	made = block_new(length + 1U, request, kind, result);
	if (made == NULL)
		return ENOMEM;
	cursor = (char *)(made + 1);

	/* Fills the members the frame carries. */
	switch (op) {
	case ACP_OP_ACCOUNTS:
		error = read_accounts(made, &cursor, body, length);
		if (error != 0) {
			keiui_online_answer_discard(made);
			return error;
		}

		break;
	case ACP_OP_SECRET:
		read_token(made, &cursor, body, length);
		break;
	case ACP_OP_OPEN:
		read_open(made, &cursor, body, length);
		break;
	default:
		read_end(made, &cursor, body, length);
		break;
	}

	/* Succeeded: the caller owns the answer. */
	*block = made;
	return 0;
}

/*
 * Gives the kind of the answers to a request.
 */
unsigned
keiui_online_answer_kind(
	uint16_t asked)
{
	/* A list and a token keep their kind even when they fail. */
	if (asked == ACP_OP_LIST)
		return KL_ONLINE_ANSWER_ACCOUNTS;
	if (asked == ACP_OP_TOKEN)
		return KL_ONLINE_ANSWER_TOKEN;

	/* Every other request ends with END. */
	return KL_ONLINE_ANSWER_END;
}

/*
 * Wipes an answer and frees it.
 */
void
keiui_online_answer_discard(
	struct keiui_online_block *block)
{
	size_t size;

	/* Nothing to free. */
	if (block == NULL)
		return;

	/* The whole allocation, which may hold a secret. */
	size = block->size;
	explicit_bzero(block, size);
	free(block);
}

/* Allocates a cleared block with room for strings after it. */
static struct keiui_online_block *
block_new(
	size_t room,
	uint32_t request,
	unsigned kind,
	unsigned result)
{
	struct keiui_online_block *block;
	size_t size;

	/* The block and its strings, all zero. */
	size = sizeof(*block) + room;
	block = calloc(1U, size);
	if (block == NULL)
		return NULL;
	block->size = size;

	/* What every answer says. */
	block->answer.request = request;
	block->answer.kind = kind;
	block->answer.result = result;

	/* Succeeded: the block is the caller's. */
	return block;
}

/* Copies an item's bytes, with a zero after them, to the next free room. */
static const char *
keep(
	char **cursor,
	const struct acp_item *item)
{
	char *text;

	/* The copy; the block was cleared, so the zero is there already. */
	text = *cursor;
	if (item->length != 0)
		memcpy(text, item->data, item->length);
	*cursor = text + item->length + 1U;

	/* The string in the block. */
	return text;
}

/* Finds the item of a tag in a body: 1 with it, or 0. */
static int
find(
	const void *body,
	size_t length,
	uint16_t tag,
	struct acp_item *item)
{
	struct acp_reader reader;
	int found;

	/* Walks the items until the tag or the end. */
	acp_read(&reader, body, length);
	for (;;) {
		found = acp_next(&reader, item);
		if (found <= 0)
			break;
		if (item->tag == tag)
			return 1;
	}

	/* The body has no such item. */
	return 0;
}

/* Reads a 32-bit item of a body, 0 when it is not there. */
static uint32_t
number_of(
	const void *body,
	size_t length,
	uint16_t tag)
{
	struct acp_item item;
	uint32_t value;
	int found;
	int error;

	/* The item. */
	found = find(body, length, tag, &item);
	if (!found)
		return 0;

	/* Its number; acp_check has checked its size. */
	error = acp_u32(&item, &value);
	if (error != 0)
		return 0;

	/* The number. */
	return value;
}

/* Fills the accounts of an ACCOUNTS answer. */
static int
read_accounts(
	struct keiui_online_block *block,
	char **cursor,
	const void *body,
	size_t length)
{
	struct acp_reader reader;
	struct acp_item item;
	size_t count;
	int found;

	/* Each account in turn, at most as many as the block holds. */
	count = 0;
	acp_read(&reader, body, length);
	for (;;) {
		found = acp_next(&reader, &item);
		if (found <= 0)
			break;
		if (item.tag != ACP_TAG_ACCOUNT)
			continue;
		if (count >= ACP_ACCOUNTS_MAX)
			return EPROTO;
		read_account(&block->accounts[count], cursor, item.data, item.length);
		block->pointers[count] = &block->accounts[count];
		count++;
	}

	/* The list and what can be added. */
	block->answer.accounts = block->pointers;
	block->answer.account_count = count;
	block->answer.services = number_of(body, length, ACP_TAG_SERVICES);

	/* Succeeded. */
	return 0;
}

/* Fills one account from its items. */
static void
read_account(
	struct kl_online_account *account,
	char **cursor,
	const void *body,
	size_t length)
{
	struct acp_reader reader;
	struct acp_item item;
	uint64_t used;
	int found;
	int error;

	/* Each item of the account, by its tag. */
	acp_read(&reader, body, length);
	for (;;) {
		found = acp_next(&reader, &item);
		if (found <= 0)
			break;
		switch (item.tag) {
		case ACP_TAG_ID:
			account->id = keep(cursor, &item);
			break;
		case ACP_TAG_ADDRESS:
			account->address = keep(cursor, &item);
			break;
		case ACP_TAG_NAME:
			account->name = keep(cursor, &item);
			break;
		case ACP_TAG_USED:
			error = acp_u64(&item, &used);
			if (error == 0)
				account->used = (int64_t)used;
			break;
		default:
			break;
		}
	}

	/* The numbers. */
	account->service = number_of(body, length, ACP_TAG_SERVICE);
	account->uses = number_of(body, length, ACP_TAG_USES);
	account->offered = number_of(body, length, ACP_TAG_OFFERED);
	account->state = number_of(body, length, ACP_TAG_STATE);
}

/* Fills a TOKEN answer from a SECRET frame. */
static void
read_token(
	struct keiui_online_block *block,
	char **cursor,
	const void *body,
	size_t length)
{
	struct acp_reader reader;
	struct acp_item item;
	uint64_t serial;
	int found;
	int error;

	/* The strings and the serial. */
	acp_read(&reader, body, length);
	for (;;) {
		found = acp_next(&reader, &item);
		if (found <= 0)
			break;
		switch (item.tag) {
		case ACP_TAG_SECRET:
			block->answer.secret = keep(cursor, &item);
			block->answer.secret_length = item.length;
			break;
		case ACP_TAG_USER:
			block->answer.user = keep(cursor, &item);
			break;
		case ACP_TAG_SERIAL:
			error = acp_u64(&item, &serial);
			if (error == 0)
				block->answer.serial = serial;
			break;
		default:
			break;
		}
	}

	/* The numbers. */
	block->answer.password = (int)number_of(body, length, ACP_TAG_PASSWORD);
	block->answer.valid = number_of(body, length, ACP_TAG_VALID);
}

/* Fills an OPEN answer. */
static void
read_open(
	struct keiui_online_block *block,
	char **cursor,
	const void *body,
	size_t length)
{
	struct acp_item item;
	int found;

	/* The page to open. */
	found = find(body, length, ACP_TAG_URL, &item);
	if (found)
		block->answer.url = keep(cursor, &item);

	/* The page an administrator approves on, if there is one. */
	found = find(body, length, ACP_TAG_ADMIN_URL, &item);
	if (found)
		block->answer.admin_url = keep(cursor, &item);
}

/* Fills an answer from an END frame. */
static void
read_end(
	struct keiui_online_block *block,
	char **cursor,
	const void *body,
	size_t length)
{
	struct acp_item item;
	int found;

	/* How long the service asks to wait. */
	block->answer.retry_after = number_of(body, length, ACP_TAG_RETRY_AFTER);

	/* The account a sign-in ended in. */
	found = find(body, length, ACP_TAG_ID, &item);
	if (found)
		block->answer.id = keep(cursor, &item);

	/* The service's own code. */
	found = find(body, length, ACP_TAG_DETAIL, &item);
	if (found)
		block->answer.detail = keep(cursor, &item);

	/* The page an administrator approves on. */
	found = find(body, length, ACP_TAG_ADMIN_URL, &item);
	if (found)
		block->answer.admin_url = keep(cursor, &item);
}
