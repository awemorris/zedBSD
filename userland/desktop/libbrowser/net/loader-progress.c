/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The loader's hand-over of a response that is still coming.
 *
 * A request made with a progress callback (net_loader_client_send_progress)
 * is told what its response is while the bytes are still arriving: first its
 * head (the status and the header lines), then its body as it is decoded (the
 * chunks put together, and a gzip, brotli or zstd body decoded), each time the network
 * thread has read more.  The callback of the request's end still gives the
 * whole body, which is the authority: what was handed over is a prefix of it,
 * so a request that stops handing over (a response of another kind, a stream
 * that cannot be decoded) loses nothing.
 *
 * The network thread decodes the raw bytes it has read from where it stopped
 * (loader_decode), and puts the result on the request, under the loader's
 * lock, with the request on its client's progressed list.  The client's
 * dispatch takes the list and calls each request's progress callback, which
 * takes what is waiting (net_request_take_progress).
 *
 * A request given away to be streamed (net_request_give) keeps no body: the
 * raw bytes decoded are dropped, and while its client has LOADER_STREAM_WAIT
 * bytes to take, it is held back until they are taken.
 */

#include "net/coding.h"
#include "net/net.h"
#include "net/loader-private.h"
#include "net/record.h"

#include <zlib/zlib.h>

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The most bytes of a gzip header the loader waits to see whole (its name and comment may be long). */
#define LOADER_GZIP_HEADER_MAX	65536U

static int loader_progress_begin(struct net_request *request, size_t body_start, struct net_http_head *head, struct wb_buffer *headers, struct wb_buffer *url, int *eligible);
static int loader_progress_body(struct net_request *request, struct wb_buffer *fresh, int streaming);
static int loader_progress_inflate(struct loader_decode *decode, const struct wb_buffer *coded, struct wb_buffer *fresh, int streaming);
static int loader_progress_decode(struct loader_decode *decode, const struct wb_buffer *coded, struct wb_buffer *fresh, int streaming);
static void loader_stream_drop(struct net_request *request, size_t body_start);

/*
 * Hands over what a request's response is so far.
 *
 * body_start is where the body begins in the request's raw bytes, whose
 * header lines are whole.  The first call hands over the head, when the
 * response is of a kind that is handed over in parts; each call after it
 * hands over the body that has been decoded since.  Returns 0, or ENOMEM
 * (the request fails: what was handed over could not be kept whole).
 */
int
loader_progress(
	struct net_request *request,
	size_t body_start)
{
	struct net_http_head head;
	struct net_loader_client *client;
	struct net_loader *loader;
	struct loader_decode *decode;
	struct wb_buffer headers;
	struct wb_buffer url;
	struct wb_buffer fresh;
	int new_head;
	int eligible;
	int streaming;
	int recording;
	int error;

	/* A request that asked for no progress, or whose response is left to its end. */
	decode = &request->decode;
	if (request->on_progress == NULL)
		return 0;
	if (decode->off)
		return 0;

	/* The head, the first time. */
	wb_buffer_init(&headers);
	wb_buffer_init(&url);
	wb_buffer_init(&fresh);
	new_head = 0;
	memset(&head, 0, sizeof(head));
	if (!decode->head) {
		error = loader_progress_begin(request, body_start, &head, &headers, &url, &eligible);
		if (error != 0) {
			wb_buffer_release(&headers);
			wb_buffer_release(&url);
			return error;
		}

		/* A response of another kind is left to the callback of the request's end. */
		if (!eligible) {
			decode->off = 1;
			wb_buffer_release(&headers);
			wb_buffer_release(&url);
			return 0;
		}
		new_head = 1;
	}

	/* Whether it is streamed, as it stands for these bytes. */
	loader = request->loader;
	wb_mutex_lock(&loader->lock);
	streaming = request->streaming;
	wb_mutex_unlock(&loader->lock);

	/* The body that came since. */
	error = loader_progress_body(request, &fresh, streaming);
	if (error != 0) {
		wb_buffer_release(&headers);
		wb_buffer_release(&url);
		wb_buffer_release(&fresh);
		return error;
	}

	/* Nothing new to tell. */
	if (!new_head && fresh.length == 0) {
		wb_buffer_release(&headers);
		wb_buffer_release(&url);
		wb_buffer_release(&fresh);
		return 0;
	}

	/* What came waits on the request for its client's thread, which is put on the client's progressed list unless it is there. */
	wb_mutex_lock(&loader->lock);

	client = request->client;
	error = 0;
	if (!client->closing) {
		if (new_head) {
			wb_buffer_release(&request->given_headers);
			request->given_headers = headers;
			wb_buffer_init(&headers);
			wb_buffer_release(&request->given_url);
			request->given_url = url;
			wb_buffer_init(&url);
			request->given_status = head.status;
			request->given_redirects = request->response.redirects;
			request->given_opener_policy_hops = request->response.opener_policy_hops;
			request->given_origin_changes = request->response.origin_changes;
			request->given_timing = request->timing;
			request->given_head = 1;
		}
		if (fresh.length != 0)
			error = wb_buffer_append(&request->given_bytes, fresh.data, fresh.length);
		if (error == 0)
			loader_progress_queue(request, client);

		/* A streamed request whose client has too much to take is held back. */
		if (streaming && request->given_bytes.length >= LOADER_STREAM_WAIT) {
			request->paused = 1;
			request->held = 1;
		}
	}

	wb_mutex_unlock(&loader->lock);

	/*
	 * A streamed request keeps none of what was decoded (but for the engine's records, which keep the bytes as they
	 * came), and nobody waits to take its answer from the cache.
	 */
	if (streaming && error == 0) {
		request->unkept = 1;
		recording = net_record_recording();
		if (!recording)
			loader_stream_drop(request, body_start);
	}

	/* The network thread tells the clients of the news when it next hands requests over. */
	loader->progress_news = 1;
	wb_buffer_release(&headers);
	wb_buffer_release(&url);
	wb_buffer_release(&fresh);
	return error;
}

/*
 * Puts a request on its client's progressed list unless it is there, for the
 * client's thread to be told.  Under the loader's lock; the client is not
 * closing.
 */
void
loader_progress_queue(
	struct net_request *request,
	struct net_loader_client *client)
{
	/* Already waiting. */
	if (request->progress_queued)
		return;

	/* Last on the list, in the order the news came. */
	request->progress_queued = 1;
	request->progress_next = NULL;
	if (client->progressed_last != NULL)
		client->progressed_last->progress_next = request;
	else
		client->progressed = request;
	client->progressed_last = request;
	client->tell = 1;
}

/*
 * Hands over how many bytes of a request's own body went out.
 *
 * sent counts from the body's first byte.  Only a request that is told of
 * progress and has a body is told, and only until its head is handed over
 * (the upload is over then); a count that is not more than the last handed
 * over is left.  It takes no memory, so it cannot fail.
 */
void
loader_progress_sent(
	struct net_request *request,
	size_t sent)
{
	struct net_loader_client *client;
	struct net_loader *loader;

	/* Nothing to tell, or nothing new. */
	if (request->on_progress == NULL || !request->has_body)
		return;
	if (request->decode.head || request->decode.off)
		return;
	if (sent <= request->sent_told)
		return;
	request->sent_told = sent;

	/* What went waits on the request, which is put on the client's progressed list. */
	loader = request->loader;
	wb_mutex_lock(&loader->lock);
	client = request->client;
	if (!client->closing) {
		request->given_sent = sent;
		request->given_sent_moved = 1;
		loader_progress_queue(request, client);
	}
	wb_mutex_unlock(&loader->lock);

	/* The network thread tells the clients of the news when it next hands requests over. */
	loader->progress_news = 1;
}

/*
 * Clears what a request keeps of the response it starts again.
 *
 * A request whose head was handed over cannot start again (its callback
 * would be told of a second response): it fails with ECONNRESET.
 */
int
loader_progress_reset(
	struct net_request *request)
{
	/* The head went: the response is not taken back. */
	if (request->decode.head)
		return ECONNRESET;

	/* Nothing handed over: the walk begins again. */
	loader_progress_release(request);
	memset(&request->decode, 0, sizeof(request->decode));
	return 0;
}

/* Lets go of the inflater or the decoder a request keeps for its response. */
void
loader_progress_release(
	struct net_request *request)
{
	z_stream *stream;

	/* The bytes of a gzip header not yet whole. */
	wb_buffer_release(&request->decode.pending);

	/* The decoder of a coding that has one. */
	net_decoder_free(request->decode.decoder);
	request->decode.decoder = NULL;

	/* No inflater. */
	stream = request->decode.inflater;
	if (stream == NULL)
		return;

	/* The inflater and its memory. */
	inflateEnd(stream);
	free(stream);
	request->decode.inflater = NULL;
}

/*
 * Moves what a request's response is so far to the caller's progress.
 *
 * The head comes once (head is 1, with the status, header lines and URL);
 * the bytes are those that came since the last call; sent_moved says how
 * many bytes of the request's body went out (sent) grew since the last call.
 */
void
net_request_take_progress(
	struct net_request *request,
	struct net_progress *progress)
{
	struct net_loader *loader;
	int paused;

	/* What is waiting, under the lock the network thread puts it under. */
	loader = request->loader;
	wb_mutex_lock(&loader->lock);

	progress->head = 0;
	progress->status = 0;
	progress->redirects = 0;
	progress->opener_policy_hops = 0;
	progress->origin_changes = 0;
	progress->sent_moved = request->given_sent_moved;
	progress->sent = request->given_sent;
	request->given_sent_moved = 0;
	if (request->given_head == 1) {
		progress->head = 1;
		progress->status = request->given_status;
		progress->redirects = request->given_redirects;
		progress->opener_policy_hops = request->given_opener_policy_hops;
		progress->origin_changes = request->given_origin_changes;
		progress->timing = request->given_timing;
		request->given_head = 2;
		wb_buffer_release(&progress->headers);
		progress->headers = request->given_headers;
		wb_buffer_init(&request->given_headers);
		wb_buffer_release(&progress->url);
		progress->url = request->given_url;
		wb_buffer_init(&request->given_url);
	}
	wb_buffer_release(&progress->bytes);
	progress->bytes = request->given_bytes;
	wb_buffer_init(&request->given_bytes);

	/* A request held back for what was just taken is read on. */
	paused = request->paused;
	if (paused) {
		request->paused = 0;
		loader->resume_asked = 1;
	}

	wb_mutex_unlock(&loader->lock);

	/* The network thread reads it on. */
	if (paused)
		loader_poke(loader);
}

/* Starts a progress with nothing in it. */
void
net_progress_init(
	struct net_progress *progress)
{
	/* No head, and the buffers empty. */
	memset(progress, 0, sizeof(*progress));
	wb_buffer_init(&progress->headers);
	wb_buffer_init(&progress->url);
	wb_buffer_init(&progress->bytes);
}

/* Lets go of a progress's buffers. */
void
net_progress_release(
	struct net_progress *progress)
{
	/* The three buffers. */
	wb_buffer_release(&progress->headers);
	wb_buffer_release(&progress->url);
	wb_buffer_release(&progress->bytes);
}

/*
 * Reads the head of a request's response for the first hand-over.
 *
 * *eligible says the response is handed over in parts: not a status before
 * the final one, a redirect, a 304 (the kept body is the answer), an answer
 * to HEAD, or a deflate body (whether it is a zlib stream or raw deflate is
 * found out from its end).  Then the decoding of its body is set up.  Returns
 * 0, or ENOMEM.
 */
static int
loader_progress_begin(
	struct net_request *request,
	size_t body_start,
	struct net_http_head *head,
	struct wb_buffer *headers,
	struct wb_buffer *url,
	int *eligible)
{
	struct loader_decode *decode;
	int differs;
	int refused;
	int redirect;
	int error;

	/* The status, and the facts of the body's decoding. */
	*eligible = 0;
	decode = &request->decode;
	error = net_http_parse_head(&request->url, request->raw.data, body_start, head, headers);
	if (error == ENOMEM)
		return error;

	/* A head that cannot be read is for the callback of the request's end to report. */
	if (error != 0)
		return 0;

	/* An answer before the final one is not the response. */
	if (head->status < 200)
		return 0;

	/* A redirect is followed or taken as a whole. */
	redirect = net_http_is_redirect(head->status);
	if (redirect)
		return 0;

	/* A 304 is the kept body, which only the end of the request has. */
	if (head->status == 304)
		return 0;

	/* One its Cross-Origin-Resource-Policy keeps from the document that asks fails as a whole. */
	refused = net_http_resource_refused(request->kind, request->mode, request->cookie_initiator, &request->url, headers);
	if (refused)
		return 0;

	/* An answer to HEAD has no body. */
	if (request->method != NULL) {
		differs = strcmp(request->method, "HEAD");
		if (differs == 0)
			return 0;
	}

	/* A deflate body may be a zlib stream or raw deflate: the end of the request tells. */
	if (head->coding == NET_HTTP_CODING_DEFLATE)
		return 0;

	/* The response's URL, as the end of the request gives it. */
	error = net_url_serialize(&request->url, 0, url);
	if (error != 0)
		return error;

	/* The body is cut by chunks or by its length, from its first byte. */
	decode->chunked = head->chunked;
	decode->coding = head->coding;
	decode->left = SIZE_MAX;
	if (head->has_length)
		decode->left = head->length;
	net_http_chunks_init(&decode->chunks);
	wb_buffer_init(&decode->pending);
	decode->at = body_start;
	decode->head = 1;
	*eligible = 1;
	return 0;
}

/*
 * Decodes the raw bytes of a request's response that have come since the
 * last call: the chunks put together, or the bytes cut by the length, then
 * inflated for a gzip body or decoded for a brotli or zstd one.  The result goes to
 * fresh.  A body that cannot be
 * decoded stops being handed over (what was decoded before is kept).
 * Returns 0, or ENOMEM.
 */
static int
loader_progress_body(
	struct net_request *request,
	struct wb_buffer *fresh,
	int streaming)
{
	struct loader_decode *decode;
	struct wb_buffer coded;
	size_t take;
	int streamed;
	int error;

	/* The bytes of the body as the server coded them: without the chunking. */
	decode = &request->decode;
	wb_buffer_init(&coded);
	error = 0;
	if (decode->chunked) {
		error = net_http_chunks_walk(&decode->chunks, request->raw.data, request->raw.length, &decode->at, &coded);
	} else {
		take = 0;
		if (request->raw.length > decode->at)
			take = request->raw.length - decode->at;
		if (take > decode->left)
			take = decode->left;
		if (take != 0)
			error = wb_buffer_append(&coded, request->raw.data + decode->at, take);
		decode->at += take;
		if (decode->left != SIZE_MAX)
			decode->left -= take;
	}
	if (error != 0) {
		wb_buffer_release(&coded);
		return error;
	}

	/* Nothing came. */
	if (coded.length == 0) {
		wb_buffer_release(&coded);
		return 0;
	}

	/* A gzip body inflated, one of a coding with a decoder decoded, any other as it is. */
	streamed = net_decoder_knows(decode->coding);
	if (decode->coding == NET_HTTP_CODING_GZIP)
		error = loader_progress_inflate(decode, &coded, fresh, streaming);
	else if (streamed)
		error = loader_progress_decode(decode, &coded, fresh, streaming);
	else
		error = wb_buffer_append(fresh, coded.data, coded.length);
	wb_buffer_release(&coded);
	if (error != 0)
		return error;

	/* What was handed over, counted against the most a response may be. */
	decode->handed += fresh->length;
	return 0;
}

/*
 * Reads a gzip member's header (the ten bytes and the optional fields, as the whole body's decoding reads them) from
 * the bytes of the start of a body.  Returns 1 with where the deflate data begins in *body, 0 when more bytes are
 * needed, or -1 when the bytes are no gzip header.
 */
static int
loader_progress_gzip_header(
	const unsigned char *bytes,
	size_t length,
	size_t *body)
{
	size_t position;
	unsigned flags;

	/* The magic number and the method, as far as they have come. */
	if (length >= 1U && bytes[0] != 0x1fU)
		return -1;
	if (length >= 2U && bytes[1] != 0x8bU)
		return -1;
	if (length >= 3U && bytes[2] != 8U)
		return -1;
	if (length < 10U)
		return 0;

	/* The optional fields the flags name: extra data, a name, a comment, a header checksum. */
	flags = bytes[3];
	position = 10;
	if ((flags & 4U) != 0U) {
		if (position + 2U > length)
			return 0;
		position += 2U + (size_t)bytes[position] + ((size_t)bytes[position + 1U] << 8);
	}
	if ((flags & 8U) != 0U) {
		while (position < length && bytes[position] != 0)
			position++;
		if (position >= length)
			return 0;
		position++;
	}
	if ((flags & 16U) != 0U) {
		while (position < length && bytes[position] != 0)
			position++;
		if (position >= length)
			return 0;
		position++;
	}
	if ((flags & 2U) != 0U)
		position += 2U;
	if (position > length)
		return 0;

	/* The deflate data begins here. */
	*body = position;
	return 1;
}

/*
 * Inflates the gzip bytes that have come since the last call (coded) into
 * fresh: the header first (kept until it is whole), then the deflate data
 * as the whole body's decoding reads it.  What the inflater cannot read, or
 * a body that grows past the most a response may be, stops the hand-over there
 * (what was inflated is kept); bytes after the end of the deflate data are
 * not read.  Returns 0, or ENOMEM.
 */
static int
loader_progress_inflate(
	struct loader_decode *decode,
	const struct wb_buffer *coded,
	struct wb_buffer *fresh,
	int streaming)
{
	unsigned char out[LOADER_CHUNK];
	const unsigned char *bytes;
	z_stream *stream;
	size_t count;
	size_t body;
	size_t produced;
	int result;
	int error;

	/* A stream that ended takes nothing more. */
	if (decode->z_end)
		return 0;

	/* Before the deflate data, the header: the bytes wait until it is whole. */
	bytes = coded->data;
	count = coded->length;
	if (decode->inflater == NULL) {
		error = wb_buffer_append(&decode->pending, coded->data, coded->length);
		if (error != 0)
			return error;
		result = loader_progress_gzip_header(decode->pending.data, decode->pending.length, &body);

		/* Not a gzip header, or one too long to wait for: the rest is left to the end of the request. */
		if (result < 0 || (result == 0 && decode->pending.length > LOADER_GZIP_HEADER_MAX)) {
			decode->off = 1;
			return 0;
		}

		/* More of the header has to come. */
		if (result == 0)
			return 0;

		/* The deflate data has no zlib or gzip wrapper now. */
		stream = calloc(1, sizeof(*stream));
		if (stream == NULL)
			return ENOMEM;
		result = inflateInit2(stream, -MAX_WBITS);
		if (result != Z_OK) {
			free(stream);
			decode->off = 1;
			return 0;
		}
		decode->inflater = stream;
		bytes = decode->pending.data + body;
		count = decode->pending.length - body;
	}

	/* The bytes in, as many out as they make, a buffer at a time. */
	stream = decode->inflater;
	stream->next_in = (Bytef *)(uintptr_t)bytes;
	stream->avail_in = (uInt)count;
	for (;;) {
		stream->next_out = out;
		stream->avail_out = sizeof(out);
		result = inflate(stream, Z_NO_FLUSH);
		produced = sizeof(out) - stream->avail_out;

		/* What came out, within the most a response may be (a streamed one has no size limit). */
		if (produced != 0) {
			if (!streaming && decode->handed + fresh->length + produced > LOADER_MAX_RESPONSE) {
				decode->off = 1;
				break;
			}
			error = wb_buffer_append(fresh, out, produced);
			if (error != 0)
				return error;
		}

		/* The end of the deflate data. */
		if (result == Z_STREAM_END) {
			decode->z_end = 1;
			break;
		}

		/* Data that cannot be read: the rest is left to the end of the request. */
		if (result != Z_OK && result != Z_BUF_ERROR) {
			decode->off = 1;
			break;
		}

		/* All the bytes in are taken and their output is out: more input is needed. */
		if (result == Z_BUF_ERROR)
			break;
		if (stream->avail_in == 0 && stream->avail_out != 0)
			break;
	}

	/* The header's bytes are not needed any more. */
	wb_buffer_release(&decode->pending);

	/* Succeeded: what the bytes made is in fresh. */
	return 0;
}

/*
 * Decodes the bytes of a body in a coding that has a decoder (coded), which
 * came since the last call, into fresh.  A damaged body, or one that grows
 * past the most a response may be, stops the hand-over there (what was
 * decoded is kept); a streamed request has no size limit, so there the limit
 * is on what one call makes.  Returns 0, or ENOMEM.
 */
static int
loader_progress_decode(
	struct loader_decode *decode,
	const struct wb_buffer *coded,
	struct wb_buffer *fresh,
	int streaming)
{
	size_t limit;
	int ended;
	int error;

	/* The decoder is made with the body's first bytes. */
	if (decode->decoder == NULL) {
		decode->decoder = net_decoder_new(decode->coding);
		if (decode->decoder == NULL)
			return ENOMEM;
	}

	/* What is left of the most a response may be. */
	limit = LOADER_MAX_RESPONSE;
	if (!streaming) {
		limit = 0;
		if (decode->handed < LOADER_MAX_RESPONSE)
			limit = LOADER_MAX_RESPONSE - decode->handed;
	}

	/* A body that cannot be decoded is left to the end of the request, which fails it. */
	error = net_decoder_feed(decode->decoder, coded->data, coded->length, limit, fresh);
	if (error == ENOMEM)
		return error;
	if (error != 0) {
		decode->off = 1;
		return 0;
	}

	/* The end of the stream. */
	ended = net_decoder_ended(decode->decoder);
	if (ended)
		decode->z_end = 1;

	/* Succeeded: what the bytes made is in fresh. */
	return 0;
}

/*
 * Drops a streamed request's raw bytes that were decoded, from where its body begins to where the decoding stands; the
 * header lines stay, and every position into the raw bytes moves back with them.
 */
static void
loader_stream_drop(
	struct net_request *request,
	size_t body_start)
{
	struct loader_decode *decode;
	struct net_http_framing *framing;
	size_t dropped;

	/* Nothing decoded past the header lines. */
	decode = &request->decode;
	if (decode->at <= body_start)
		return;
	dropped = decode->at - body_start;

	/* The bytes not decoded yet move up, with the NUL after them. */
	memmove(request->raw.data + body_start, request->raw.data + decode->at, request->raw.length - decode->at + 1U);
	request->raw.length -= dropped;
	decode->at = body_start;

	/* The framing's walk of chunks, or where a body of a known length ends (a stream of HTTP/2 has none). */
	framing = &request->framing;
	if (framing->walked && framing->chunked)
		framing->position -= dropped;
	if (framing->walked && !framing->chunked && !framing->until_close)
		framing->body_end -= dropped;

	/* A stream of HTTP/2 holds that much less of its link's. */
	if (request->link != NULL)
		request->link->held -= dropped;
}
