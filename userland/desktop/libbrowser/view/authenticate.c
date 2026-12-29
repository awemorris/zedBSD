/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Copies of the records of the program's authenticators and file chooser (view/authenticate.h). */

#include "view/authenticate.h"

#include <stdlib.h>
#include <string.h>

/* A block of bytes being filled: the pointer of its base (NULL while only the size is measured) and what is taken. */
struct authenticate_block {
	unsigned char *base;
	size_t used;
};

/* Takes room for bytes, aligned for any record, and copies them there (the block's base NULL: only counts); NULL for none. */
static void *
authenticate_take(
	struct authenticate_block *block,
	const void *bytes,
	size_t length)
{
	unsigned char *place;

	if (bytes == NULL)
		return NULL;
	block->used = (block->used + 15U) & ~(size_t)15U;
	place = block->base == NULL ? NULL : block->base + block->used;
	if (place != NULL && length != 0)
		memcpy(place, bytes, length);
	block->used += length == 0 ? 1U : length;
	return place;
}

/* Takes a text. */
static const char *
authenticate_text(
	struct authenticate_block *block,
	const char *text)
{
	if (text == NULL)
		return NULL;
	return authenticate_take(block, text, strlen(text) + 1U);
}

/* Fills a copy of a request (or only measures it, when the block has no base): returns its size. */
static size_t
authenticate_request_fill(
	struct authenticate_block *block,
	const struct browser_authenticator_request *request,
	struct browser_authenticator_request *copy)
{
	struct browser_authenticator_credential *list;
	size_t index;

	block->used = sizeof(*copy);
	if (copy != NULL)
		*copy = *request;
	list = NULL;
	if (request->credential_count != 0 && request->credentials != NULL) {
		list = authenticate_take(block, request->credentials, request->credential_count * sizeof(*request->credentials));
		for (index = 0; index < request->credential_count; index++) {
			if (list != NULL)
				list[index].id = authenticate_take(block, request->credentials[index].id, request->credentials[index].id_length);
			else
				(void)authenticate_take(block, request->credentials[index].id, request->credentials[index].id_length);
		}
	}
	if (copy != NULL) {
		copy->credentials = list;
		copy->rp_id = authenticate_text(block, request->rp_id);
		copy->rp_name = authenticate_text(block, request->rp_name);
		copy->origin = authenticate_text(block, request->origin);
		copy->top_origin = authenticate_text(block, request->top_origin);
		copy->user_name = authenticate_text(block, request->user_name);
		copy->user_display_name = authenticate_text(block, request->user_display_name);
		copy->appid = authenticate_text(block, request->appid);
		copy->client_data_json = authenticate_take(block, request->client_data_json, request->client_data_json_length);
		copy->algorithms = authenticate_take(block, request->algorithms, request->algorithm_count * sizeof(*request->algorithms));
		copy->user_id = authenticate_take(block, request->user_id, request->user_id_length);
	} else {
		(void)authenticate_text(block, request->rp_id);
		(void)authenticate_text(block, request->rp_name);
		(void)authenticate_text(block, request->origin);
		(void)authenticate_text(block, request->top_origin);
		(void)authenticate_text(block, request->user_name);
		(void)authenticate_text(block, request->user_display_name);
		(void)authenticate_text(block, request->appid);
		(void)authenticate_take(block, request->client_data_json, request->client_data_json_length);
		(void)authenticate_take(block, request->algorithms, request->algorithm_count * sizeof(*request->algorithms));
		(void)authenticate_take(block, request->user_id, request->user_id_length);
	}
	return block->used;
}

/* Copies a request, one allocation; NULL when memory is short. */
struct browser_authenticator_request *
view_authenticator_request_copy(
	const struct browser_authenticator_request *request)
{
	struct authenticate_block block;
	struct browser_authenticator_request *copy;
	size_t size;

	/* The size, then the copy. */
	block.base = NULL;
	block.used = 0;
	size = authenticate_request_fill(&block, request, NULL);
	copy = malloc(size);
	if (copy == NULL)
		return NULL;
	block.base = (unsigned char *)copy;
	block.used = 0;
	(void)authenticate_request_fill(&block, request, copy);
	return copy;
}

/* Fills a copy of a result (or measures it): returns its size. */
static size_t
authenticate_result_fill(
	struct authenticate_block *block,
	const struct browser_authenticator_result *result,
	struct browser_authenticator_result *copy)
{
	const unsigned char *id;
	const unsigned char *data;
	const unsigned char *signature;
	const unsigned char *handle;
	const char *format;
	const unsigned char *statement;
	const unsigned char *u2f_signature;
	const unsigned char *u2f_key;
	const unsigned char *u2f_certificate;

	block->used = sizeof(*copy);
	id = authenticate_take(block, result->credential_id, result->credential_id_length);
	data = authenticate_take(block, result->authenticator_data, result->authenticator_data_length);
	signature = authenticate_take(block, result->signature, result->signature_length);
	handle = authenticate_take(block, result->user_handle, result->user_handle_length);
	format = authenticate_text(block, result->attestation_format);
	statement = authenticate_take(block, result->attestation_statement, result->attestation_statement_length);
	u2f_signature = authenticate_take(block, result->u2f_signature, result->u2f_signature_length);
	u2f_key = authenticate_take(block, result->u2f_public_key, 65U);
	u2f_certificate = authenticate_take(block, result->u2f_certificate, result->u2f_certificate_length);
	if (copy != NULL) {
		*copy = *result;
		copy->credential_id = id;
		copy->authenticator_data = data;
		copy->signature = signature;
		copy->user_handle = handle;
		copy->attestation_format = format;
		copy->attestation_statement = statement;
		copy->u2f_signature = u2f_signature;
		copy->u2f_public_key = u2f_key;
		copy->u2f_certificate = u2f_certificate;
	}
	return block->used;
}

/* Copies a result, one allocation; NULL when memory is short. */
struct browser_authenticator_result *
view_authenticator_result_copy(
	const struct browser_authenticator_result *result)
{
	struct authenticate_block block;
	struct browser_authenticator_result *copy;
	size_t size;

	block.base = NULL;
	block.used = 0;
	size = authenticate_result_fill(&block, result, NULL);
	copy = malloc(size);
	if (copy == NULL)
		return NULL;
	block.base = (unsigned char *)copy;
	block.used = 0;
	(void)authenticate_result_fill(&block, result, copy);
	return copy;
}

/* Copies a request for files, with its extensions, in one block; NULL when memory is short. */
struct browser_file_request *
view_file_request_copy(
	const struct browser_file_request *request)
{
	struct authenticate_block block;
	struct browser_file_request *copy;

	/* The size: the record, then the text. */
	block.base = NULL;
	block.used = sizeof(*copy);
	(void)authenticate_text(&block, request->extensions);
	copy = malloc(block.used);
	if (copy == NULL)
		return NULL;

	/* The record, and the text after it. */
	*copy = *request;
	block.base = (unsigned char *)copy;
	block.used = sizeof(*copy);
	copy->extensions = authenticate_text(&block, request->extensions);

	/* Succeeded: the copy. */
	return copy;
}

/* Copies the paths of an answer (at least one) and their array, in one block; NULL when memory is short. */
const char **
view_file_paths_copy(
	const char *const *paths,
	size_t count)
{
	struct authenticate_block block;
	const char **copy;
	size_t index;

	/* The size: the array, then each path. */
	block.base = NULL;
	block.used = count * sizeof(*copy);
	for (index = 0; index < count; index++)
		(void)authenticate_text(&block, paths[index]);
	copy = malloc(block.used);
	if (copy == NULL)
		return NULL;

	/* The paths, after the array that names them. */
	block.base = (unsigned char *)copy;
	block.used = count * sizeof(*copy);
	for (index = 0; index < count; index++)
		copy[index] = authenticate_text(&block, paths[index]);

	/* Succeeded: the copy. */
	return copy;
}
