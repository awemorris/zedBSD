/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What is taken from Microsoft Graph one message at a time: the whole message
 * into a file.
 */

#include "userland/desktop/mailsync/graph.h"

#include "userland/desktop/libonline/http.h"
#include "userland/desktop/mailsync/graph-internal.h"
#include "userland/desktop/mailsync/graph-json.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

/*
 * Writes the whole message of an id into a file (struct mail_remote's body).
 *
 * The file output is written from its start and then has the length of the
 * message.  OL_MISSING: the service has it no more.
 */
void
mg_body(
	struct mail_line *line,
	const char *id,
	int output,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	char encoded[MG_ID_MAX * 3U + 1U];
	struct ol_call call;
	int status;
	int error;

	memset(outcome, 0, sizeof(*outcome));

	/* An id too long to ask for is refused. */
	error = mg_encode(id, encoded, sizeof(encoded));
	if (error == 0)
		error = mg_url(line, url, sizeof(url), "/me/messages/%s/$value", encoded);
	if (error != 0) {
		outcome->kind = OL_REFUSED;
		return;
	}

	/* The bytes go into the file as they come; a retry writes from the start again. */
	mg_call_begin(line, &call, url, 0U);
	call.request.output = output;
	call.request.output_offset = 0;
	call.request.output_max = MAIL_BODY_MAX;
	ol_session_call(line->session, line->http, &call, outcome);

	/* What an earlier try left behind the message is cut off. */
	if (outcome->kind == OL_DONE) {
		status = ftruncate(output, (off_t)outcome->reply.received);
		if (status != 0)
			outcome->kind = OL_FAILED;
	}
	ol_reply_clear(&outcome->reply);
}
