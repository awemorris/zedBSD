/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The natives of WebAuthn: what the prelude's navigator.credentials asks of the engine and the host.
 *
 * - webauthnAvailable(): whether the program can ask an authenticator (its callback, or the software one of the
 *   tests).
 * - webauthnBegin(kind, request, callback): checks a request (0 get, 1 create; request is a record of items,
 *   webauthn-core.h) as the specification asks of the client, makes its client data, and hands it to the host (2: only
 *   checks that the document may use the relying party's ID, and returns no items when it may).  It returns a record:
 *   an error (items 10, 11: a DOMException's name and message), or the request's number (1), the client data's bytes
 *   (2) and, when the host answered at once, the answer (3, a record of the same kind the callback gets).  A request
 *   that is not answered yet calls callback(record) later, with an error or the answer's items.
 * - webauthnCancel(id): the page ended the request (abort, timeout, a newer request); the host is told.
 *
 * A document may ask only when its permissions policy gives it the feature: its frames (bind_frame_permissions,
 * fixed when the document is made) and its own response's Permissions-Policy (bind_window_declare_policy).  A
 * registration in a frame of another origin also needs the user's activation.
 *
 * The record's items, from the prelude (kind, tag, content):
 *   1 relying party ID (text), 2 challenge, 3 timeout in milliseconds (4 bytes), 4 user verification (1 byte:
 *   0 discouraged, 1 preferred, 2 required), 5 a credential (a record of 1 ID, 2 transports' bits), 6 resident key
 *   (as 4), 7 attachment (1 byte: 0 any, 1 platform, 2 cross-platform), 8 an algorithm (4 bytes, signed), 9 user ID,
 *   10 user name, 11 user display name, 12 attestation (1 byte), 13 appid (text), 14 credProps asked (1 byte),
 *   15 relying party name (text).
 * The answer's items: 20 credential ID, 21 authenticator data, 22 signature, 23 user handle, 24 attestation object,
 *   25 transports (1 byte), 26 attachment (1 byte), 27 appid used (1 byte), 28 credProps' rk (1 byte: 1 false,
 *   2 true; absent: not known).
 */

#include "bind/internal.h"
#include "bind/webauthn-core.h"
#include "bind/webauthn-virtual.h"
#include "base/media-type.h"
#include "js/builtin.h"
#include "net/net.h"

#include <browser/browser.h>
#include <crypto/evp.h>

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The most credentials and algorithms a request lists, and the timeouts the engine allows (milliseconds). */
#define WEBAUTHN_CREDENTIALS_MAX	256U
#define WEBAUTHN_ALGORITHMS_MAX		32U
#define WEBAUTHN_TIMEOUT_DEFAULT	300000U
#define WEBAUTHN_TIMEOUT_MIN		10000U
#define WEBAUTHN_TIMEOUT_MAX		600000U

/* The features of the permissions policy WebAuthn, the clipboard's reads and full screen ask, and their names. */
static const struct {
	unsigned permission;
	const char *feature;
} webauthn_features[] = {
	{ BIND_PERMISSION_CREDENTIALS_GET, "publickey-credentials-get" },
	{ BIND_PERMISSION_CREDENTIALS_CREATE, "publickey-credentials-create" },
	{ BIND_PERMISSION_CLIPBOARD_READ, "clipboard-read" },
	{ BIND_PERMISSION_FULLSCREEN, "fullscreen" }
};

/* The items of a request. */
enum {
	WA_RP_ID = 1, WA_CHALLENGE, WA_TIMEOUT, WA_USER_VERIFICATION, WA_CREDENTIAL, WA_RESIDENT_KEY, WA_ATTACHMENT, WA_ALGORITHM,
	WA_USER_ID, WA_USER_NAME, WA_USER_DISPLAY_NAME, WA_ATTESTATION, WA_APPID, WA_CRED_PROPS, WA_RP_NAME
};

/* The items of a record the natives return, and of an answer. */
enum {
	WA_OUT_ID = 1, WA_OUT_CLIENT_DATA, WA_OUT_IMMEDIATE, WA_OUT_ERROR_NAME = 10, WA_OUT_ERROR_MESSAGE,
	WA_OUT_CREDENTIAL_ID = 20, WA_OUT_AUTH_DATA, WA_OUT_SIGNATURE, WA_OUT_USER_HANDLE, WA_OUT_ATTESTATION, WA_OUT_TRANSPORTS,
	WA_OUT_ATTACHMENT, WA_OUT_APPID_USED, WA_OUT_RK
};

/* The COSE algorithms the engine passes on: ES256, EdDSA, RS256. */
#define WEBAUTHN_ALG_ES256	(-7)
#define WEBAUTHN_ALG_EDDSA	(-8)
#define WEBAUTHN_ALG_RS256	(-257)

/*
 * A request under way: its number, the window, the script's callback (a heap root), the request's facts the answer
 * is checked and completed with (the SHA-256 of the relying party's ID and of the appid, the attestation asked for,
 * the credential asked for when only one was, whether credProps was asked and whether the engine's own software
 * authenticator answers), and, for an answer that came while the host was starting it, the answer's record.
 */
struct bind_webauthn_pending {
	struct bind_webauthn_pending *next;
	struct bind_window *window;
	uint64_t id;
	struct vm_cell *callback;
	int create;
	int starting;
	int done;
	int software;
	int attestation;
	int credential_properties;
	int has_appid;
	unsigned char rp_hash[32];
	unsigned char appid_hash[32];
	unsigned char single_id[255];
	size_t single_id_length;
	struct webauthn_bytes answer;
};

/* A request, parsed from its record: the texts are copies, the rest points into the record. */
struct webauthn_options {
	char *rp_id;
	char *rp_name;
	char *user_name;
	char *user_display_name;
	char *appid;
	const unsigned char *challenge;
	size_t challenge_length;
	const unsigned char *user_id;
	size_t user_id_length;
	uint32_t timeout;
	int has_timeout;
	int user_verification;
	int resident_key;
	int attachment;
	int attestation;
	int credential_properties;
	struct browser_authenticator_credential *credentials;
	size_t credential_count;
	int32_t algorithms[WEBAUTHN_ALGORITHMS_MAX];
	size_t algorithm_count;
};

static int webauthn_native_available(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int webauthn_native_begin(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int webauthn_native_cancel(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int webauthn_available(struct bind_window *window);
static int webauthn_parse(const unsigned char *bytes, size_t length, struct webauthn_options *options);
static void webauthn_options_release(struct webauthn_options *options);
static char *webauthn_text(const unsigned char *bytes, size_t length);
static int webauthn_failure(struct webauthn_bytes *out, const char *name, const char *message);
static int webauthn_permission(struct bind_window *window, unsigned permission, int *cross_origin, struct wb_buffer *top_origin, const char **refusal);
static int webauthn_policy_origin(const char *text, size_t length, struct webauthn_bytes *out);
static int webauthn_allow_normalize(const char *allow, size_t length, struct wb_buffer *out);
static int webauthn_frame_source(struct bind_window *parent, struct dom_element *frame, struct wb_buffer *out);
static void webauthn_sha256(const void *data, size_t length, unsigned char *out);
static void webauthn_pending_unlink(struct bind_window *window, struct bind_webauthn_pending *pending);
static void webauthn_pending_release(struct vm_heap *heap, struct bind_webauthn_pending *pending);
static void webauthn_pending_free(struct bind_window *window, struct bind_webauthn_pending *pending);
static struct bind_webauthn_pending *webauthn_find(struct bind_window *window, uint64_t id);
static int webauthn_answer_record(const struct bind_webauthn_pending *pending, const struct browser_authenticator_result *result, struct webauthn_bytes *out);
static const char *webauthn_status_name(int status, const char **message);
static int webauthn_record_value(struct vm_realm *realm, const struct webauthn_bytes *record, vm_value *value);

/* The natives of the table. */
struct webauthn_native {
	const char *name;
	unsigned length;
	int (*function)(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
};

static const struct webauthn_native webauthn_natives[] = {
	{ "webauthnAvailable", 0, webauthn_native_available },
	{ "webauthnBegin", 3, webauthn_native_begin },
	{ "webauthnCancel", 1, webauthn_native_cancel }
};

/* Adds the natives of WebAuthn to the prelude's natives. */
int
bind_webauthn_natives(
	struct vm_realm *realm,
	struct vm_object *natives)
{
	struct vm_function *function;
	size_t index;
	vm_value natives_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	natives_value = vm_value_cell(natives);
	vm_pin_argument(realm->heap, &natives_value);

	status = 0;
	for (index = 0; status == 0 && index < sizeof(webauthn_natives) / sizeof(webauthn_natives[0]); index++) {
		status = js_builtin_function(realm, webauthn_natives[index].name, webauthn_natives[index].length, webauthn_natives[index].function, NULL, &function);
		if (status == 0)
			status = js_builtin_value(realm, vm_object_of(natives_value), webauthn_natives[index].name, vm_value_cell(function), JS_BUILTIN_METHOD);
	}

	/* Gives the slots back. */
	vm_pin_leave(realm->heap, mark);

	return status;
}

/* Hashes with SHA-256 (the library's: the answer is 32 bytes). */
static void
webauthn_sha256(
	const void *data,
	size_t length,
	unsigned char *out)
{
	unsigned int size;

	size = 32;
	if (EVP_Digest(data, length, out, &size, EVP_sha256(), NULL) != 1)
		memset(out, 0, 32);
}

/* Whether the program (or the tests' software authenticator) can answer. */
static int
webauthn_available(
	struct bind_window *window)
{
	if (window->detached)
		return 0;
	if (webauthn_virtual_enabled())
		return 1;
	return window->host.authenticator != NULL && window->host.authenticator->available != NULL &&
	    window->host.authenticator->available(window->host.context);
}

/* webauthnAvailable(): a boolean. */
static int
webauthn_native_available(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = vm_value_boolean(webauthn_available(bind_window_of(realm)));
	return 0;
}

/* Copies bytes as a text. */
static char *
webauthn_text(
	const unsigned char *bytes,
	size_t length)
{
	char *text;

	text = malloc(length + 1U);
	if (text == NULL)
		return NULL;
	memcpy(text, bytes, length);
	text[length] = '\0';
	return text;
}

/* Frees what a parsed request owns. */
static void
webauthn_options_release(
	struct webauthn_options *options)
{
	free(options->rp_id);
	free(options->rp_name);
	free(options->user_name);
	free(options->user_display_name);
	free(options->appid);
	free(options->credentials);
	memset(options, 0, sizeof(*options));
}

/* Parses a request's record: 0, EINVAL (a record that is wrong) or ENOMEM. */
static int
webauthn_parse(
	const unsigned char *bytes,
	size_t length,
	struct webauthn_options *options)
{
	struct webauthn_reader reader;
	struct webauthn_reader inner;
	const unsigned char *content;
	const unsigned char *part;
	size_t size;
	size_t part_size;
	unsigned tag;
	unsigned inner_tag;
	int step;
	int inner_step;
	uint32_t value;
	const void *nul;

	memset(options, 0, sizeof(*options));
	options->timeout = WEBAUTHN_TIMEOUT_DEFAULT;
	options->user_verification = BROWSER_AUTHENTICATOR_PREFERRED;
	webauthn_reader_init(&reader, bytes, length);
	while ((step = webauthn_reader_next(&reader, &tag, &content, &size)) == 1) {
		value = size == 4U ? ((uint32_t)content[0] << 24) | ((uint32_t)content[1] << 16) | ((uint32_t)content[2] << 8) | content[3] : 0;
		switch (tag) {
		case WA_RP_ID:
			/* An ID with a NUL names no domain: the empty one, which no origin accepts, stands for it. */
			nul = memchr(content, '\0', size);
			if (nul != NULL)
				size = 0;
			free(options->rp_id);
			options->rp_id = webauthn_text(content, size);
			if (options->rp_id == NULL)
				return ENOMEM;
			break;
		case WA_RP_NAME:
			free(options->rp_name);
			options->rp_name = webauthn_text(content, size);
			if (options->rp_name == NULL)
				return ENOMEM;
			break;
		case WA_USER_NAME:
			free(options->user_name);
			options->user_name = webauthn_text(content, size);
			if (options->user_name == NULL)
				return ENOMEM;
			break;
		case WA_USER_DISPLAY_NAME:
			free(options->user_display_name);
			options->user_display_name = webauthn_text(content, size);
			if (options->user_display_name == NULL)
				return ENOMEM;
			break;
		case WA_APPID:
			free(options->appid);
			options->appid = webauthn_text(content, size);
			if (options->appid == NULL)
				return ENOMEM;
			break;
		case WA_CHALLENGE:
			options->challenge = content;
			options->challenge_length = size;
			break;
		case WA_USER_ID:
			options->user_id = content;
			options->user_id_length = size;
			break;
		case WA_TIMEOUT:
			if (size != 4U)
				return EINVAL;
			options->timeout = value;
			options->has_timeout = 1;
			break;
		case WA_USER_VERIFICATION:
		case WA_RESIDENT_KEY:
		case WA_ATTACHMENT:
		case WA_ATTESTATION:
		case WA_CRED_PROPS:
			if (size != 1U || content[0] > 3U)
				return EINVAL;
			if (tag == WA_USER_VERIFICATION)
				options->user_verification = content[0];
			else if (tag == WA_RESIDENT_KEY)
				options->resident_key = content[0];
			else if (tag == WA_ATTACHMENT)
				options->attachment = content[0];
			else if (tag == WA_ATTESTATION)
				options->attestation = content[0];
			else
				options->credential_properties = content[0] != 0;
			break;
		case WA_ALGORITHM:
			if (size != 4U)
				return EINVAL;
			if (options->algorithm_count < WEBAUTHN_ALGORITHMS_MAX)
				options->algorithms[options->algorithm_count++] = (int32_t)value;
			break;
		case WA_CREDENTIAL:
			if (options->credential_count >= WEBAUTHN_CREDENTIALS_MAX)
				return EINVAL;
			if (options->credentials == NULL) {
				options->credentials = calloc(WEBAUTHN_CREDENTIALS_MAX, sizeof(*options->credentials));
				if (options->credentials == NULL)
					return ENOMEM;
			}
			webauthn_reader_init(&inner, content, size);
			while ((inner_step = webauthn_reader_next(&inner, &inner_tag, &part, &part_size)) == 1) {
				if (inner_tag == 1U) {
					options->credentials[options->credential_count].id = part;
					options->credentials[options->credential_count].id_length = part_size;
				} else if (inner_tag == 2U && part_size == 1U) {
					options->credentials[options->credential_count].transports = part[0];
				}
			}
			if (inner_step < 0 || options->credentials[options->credential_count].id == NULL)
				return EINVAL;
			options->credential_count++;
			break;
		default:
			break;
		}
	}
	if (step < 0 || options->challenge == NULL)
		return EINVAL;
	return 0;
}

/* Writes an error as a record. */
static int
webauthn_failure(
	struct webauthn_bytes *out,
	const char *name,
	const char *message)
{
	webauthn_item(out, WA_OUT_ERROR_NAME, name, strlen(name));
	return webauthn_item(out, WA_OUT_ERROR_MESSAGE, message, strlen(message));
}

/*
 * Checks that the window's document has the feature, and tells whether it is in a frame of another origin: an ancestor
 * of its agent, or a document of another agent that embeds it, has an origin other than its own.  *cross_origin says
 * so, and top_origin then has the top window's origin.  Returns 0 (with *refusal set when the feature is not given),
 * or ENOMEM.
 */
static int
webauthn_permission(
	struct bind_window *window,
	unsigned permission,
	int *cross_origin,
	struct wb_buffer *top_origin,
	const char **refusal)
{
	struct bind_window *root;
	struct bind_window *parent;
	const char *own;
	const char *lines;
	const char *end;
	const char *top;
	size_t own_length;
	size_t length;
	size_t size;
	size_t top_length;
	size_t at;
	int differs;
	int opaque;
	int compared;
	int broken;
	int enabled;

	/* The feature, as the document was given it. */
	*cross_origin = 0;
	*refusal = NULL;
	enabled = bind_window_permitted(window, permission);
	if (!enabled)
		*refusal = "The feature is not enabled in this document: the permissions policy does not allow it.";

	/* The ancestors of this agent; an opaque origin is the same as no other. */
	own = bind_window_origin(window)->text;
	own_length = strlen(own);
	compared = strcmp(own, "null");
	opaque = compared == 0;
	root = window;
	broken = 0;
	while (root->frame != NULL) {
		parent = root->frame->node.document->view;
		if (parent == NULL || parent->detached) {
			broken = 1;
			break;
		}
		differs = strcmp(own, bind_window_origin(parent)->text);
		if (opaque || differs != 0)
			*cross_origin = 1;
		root = parent;
	}

	/* The documents of other agents that embed them, nearest first, each ended by LF. */
	lines = (const char *)root->embedder_origins.data;
	length = root->embedder_origins.length;
	top = NULL;
	top_length = 0;
	for (at = 0; at < length; at += size + 1U) {
		/* The line, and whether it is the window's own origin. */
		end = memchr(lines + at, '\n', length - at);
		size = length - at;
		if (end != NULL)
			size = (size_t)(end - (lines + at));
		differs = 1;
		if (!opaque && size == own_length)
			differs = memcmp(lines + at, own, size);
		if (differs != 0)
			*cross_origin = 1;
		top = lines + at;
		top_length = size;
	}

	/* A frame of another agent is embedded by a document, whose origin it has been told. */
	if (root->remote_framed && root->embedder_origins.length == 0)
		broken = 1;

	/* A chain that cannot be followed to the top is taken for another origin's, and gives nothing. */
	if (broken) {
		*cross_origin = 1;
		*refusal = "The documents that embed this one cannot be told, so the feature is not enabled in it.";
	}

	/* The top window's origin, for the client data of a frame of another origin. */
	if (!*cross_origin)
		return 0;
	if (top != NULL)
		return wb_buffer_append(top_origin, top, top_length);
	return wb_buffer_append_string(top_origin, bind_window_origin(root)->text);
}

/*
 * Copies an allow attribute (length bytes) with each origin in its allowlists written as origins are (no path, no
 * default port), which the attribute's check compares.  A word that names no origin is copied as it is.  Returns 0, or
 * ENOMEM.
 */
static int
webauthn_allow_normalize(
	const char *allow,
	size_t length,
	struct wb_buffer *out)
{
	struct wb_buffer origin;
	struct net_url url;
	const char *cursor;
	const char *end;
	const char *word;
	const char *scheme_end;
	const void *nul;
	size_t step;
	size_t size;
	int named;
	int space;
	int error;

	/* Each word and each separator of the attribute in turn. */
	wb_buffer_init(&origin);
	error = 0;
	named = 0;
	end = allow + length;
	for (cursor = allow; error == 0 && cursor < end; cursor += step) {
		/* A semicolon ends a directive; white space parts its words. */
		space = webauthn_ascii_space(*cursor);
		if (space || *cursor == ';') {
			step = 1;
			if (*cursor == ';')
				named = 0;
			error = wb_buffer_append(out, cursor, step);
			continue;
		}

		/* The word goes up to the next separator. */
		for (step = 1; cursor + step < end && cursor[step] != ';'; step++) {
			space = webauthn_ascii_space(cursor[step]);
			if (space)
				break;
		}

		/* The first word of a directive names the feature; the allowlist's "*", quoted words and a word with a NUL stay. */
		word = cursor;
		size = step;
		nul = memchr(cursor, '\0', step);
		if (named && nul == NULL && *cursor != '*' && *cursor != '\'') {
			memset(&url, 0, sizeof(url));
			wb_buffer_clear(&origin);
			error = net_url_parse(cursor, step, NULL, &url);
			if (error == 0)
				error = net_url_component(&url, NET_URL_ORIGIN, &origin);
			scheme_end = NULL;
			if (error == 0)
				scheme_end = strstr(wb_buffer_string(&origin), "://");

			/* A URL with an origin of a scheme and a host stands for it. */
			if (scheme_end != NULL) {
				word = wb_buffer_string(&origin);
				size = origin.length;
			}
			net_url_release(&url);
			if (error == EINVAL)
				error = 0;
		}
		named = 1;
		if (error == 0)
			error = wb_buffer_append(out, word, size);
	}
	wb_buffer_release(&origin);
	return error;
}

/*
 * Writes the origin an iframe's src or srcdoc names: the parent's for a srcdoc one, one without a src or an about: one,
 * else that of the src against the parent's document base.  Returns 0, or ENOMEM.
 */
static int
webauthn_frame_source(
	struct bind_window *parent,
	struct dom_element *frame,
	struct wb_buffer *out)
{
	struct bind_origin origin;
	struct net_url base;
	struct net_url url;
	struct vm_string *source;
	struct vm_string *written;
	struct wb_buffer text;
	int based;
	int parsed;
	int blank;
	int error;

	/* A document made of the srcdoc, or of nothing, has the parent's origin. */
	source = dom_attribute_ascii(frame, "src");
	written = dom_attribute_ascii(frame, "srcdoc");
	if (written != NULL || source == NULL || source->length == 0)
		return wb_buffer_append_string(out, bind_window_origin(parent)->text);

	/* The src against the base; a base that is no URL resolves only an absolute one. */
	memset(&base, 0, sizeof(base));
	memset(&url, 0, sizeof(url));
	wb_buffer_init(&text);
	based = 0;
	parsed = 0;
	error = vm_string_to_utf8(source, &text);
	if (error == 0) {
		error = bind_reflection_base(frame->node.document, &base);
		based = error == 0;
		if (error == EINVAL)
			error = 0;
	}
	if (error == 0) {
		error = net_url_parse(wb_buffer_string(&text), text.length, based ? &base : NULL, &url);
		parsed = error == 0;
		if (error == EINVAL)
			error = 0;
	}

	/* An about: one, or one that is no URL, is blank. */
	blank = 1;
	if (error == 0 && parsed)
		blank = strcmp(url.scheme, "about") == 0;

	/* A blank one is shown with the parent's origin, another has its URL's. */
	if (error == 0 && blank) {
		error = wb_buffer_append_string(out, bind_window_origin(parent)->text);
	} else if (error == 0) {
		error = bind_origin_of_url(&url, &origin);
		if (error == 0)
			error = wb_buffer_append_string(out, origin.text);
	}
	net_url_release(&url);
	net_url_release(&base);
	wb_buffer_release(&text);
	return error;
}

/* Works out the features the document of an origin in an iframe gets. */
int
bind_frame_permissions(
	struct dom_element *frame,
	const struct bind_origin *origin,
	unsigned *permissions)
{
	const struct bind_origin *parent_origin;
	struct bind_window *parent;
	struct vm_string *attribute;
	struct wb_buffer written;
	struct wb_buffer allow;
	struct wb_buffer source;
	size_t index;
	int permitted;
	int enabled;
	int same;
	int error;

	/* Without the parent's window there is nothing to give. */
	*permissions = 0;
	parent = frame->node.document->view;
	if (parent == NULL)
		return 0;
	parent_origin = bind_window_origin(parent);
	same = bind_origin_same(origin, parent_origin);

	/* The attribute, and the origin its 'src' stands for. */
	wb_buffer_init(&written);
	wb_buffer_init(&allow);
	wb_buffer_init(&source);
	error = 0;
	attribute = dom_attribute_ascii(frame, "allow");
	if (attribute != NULL)
		error = vm_string_to_utf8(attribute, &written);
	if (error == 0)
		error = webauthn_allow_normalize(wb_buffer_string(&written), written.length, &allow);
	if (error == 0)
		error = webauthn_frame_source(parent, frame, &source);

	/* Each feature the parent may use and does not keep from the origin: as the attribute says, else for the parent's origin. */
	for (index = 0; error == 0 && index < sizeof(webauthn_features) / sizeof(webauthn_features[0]); index++) {
		enabled = bind_window_permitted(parent, webauthn_features[index].permission);
		if (!enabled)
			continue;
		if (parent->declared_policy != NULL) {
			permitted = webauthn_policy_permits(parent->declared_policy, strlen(parent->declared_policy), webauthn_features[index].feature,
			    origin->text, parent_origin->text);
			if (permitted == 0)
				continue;
		}
		permitted = webauthn_allow_permits(wb_buffer_string(&allow), allow.length, webauthn_features[index].feature, origin->text,
		    wb_buffer_string(&source), parent_origin->text);

		/* allowfullscreen gives full screen to any origin, where allow does not name it. */
		if (permitted < 0 && webauthn_features[index].permission == BIND_PERMISSION_FULLSCREEN &&
		    dom_attribute_ascii(frame, "allowfullscreen") != NULL)
			permitted = 1;
		if (permitted == 1 || (permitted < 0 && same))
			*permissions |= webauthn_features[index].permission;
	}
	wb_buffer_release(&written);
	wb_buffer_release(&allow);
	wb_buffer_release(&source);
	return error;
}

/*
 * Tells whether a window's document may use a feature (BIND_PERMISSION_*):
 * its frames give it, and its own declaration does not keep it out.
 */
int
bind_window_permitted(
	struct bind_window *window,
	unsigned permission)
{
	const char *own;
	size_t index;
	int permitted;

	/* The frames' part. */
	if ((window->permissions & permission) == 0)
		return 0;

	/* The document's own, which its own origin has to pass. */
	if (window->declared_policy == NULL)
		return 1;
	own = bind_window_origin(window)->text;
	for (index = 0; index < sizeof(webauthn_features) / sizeof(webauthn_features[0]); index++) {
		if (webauthn_features[index].permission != permission)
			continue;
		permitted = webauthn_policy_permits(window->declared_policy, strlen(window->declared_policy), webauthn_features[index].feature, own, own);
		if (permitted == 0)
			return 0;
	}
	return 1;
}

/*
 * Keeps what a response's Permissions-Policy header declares of the window's
 * document; a value that cannot be read declares nothing, and the console
 * tells so.  Returns 0, or ENOMEM.
 */
int
bind_window_declare_policy(
	struct bind_window *window,
	const char *value,
	size_t length)
{
	struct webauthn_bytes declared;
	int error;

	/* The declarations, as a text ended by a NUL. */
	webauthn_bytes_init(&declared);
	error = webauthn_policy_parse(value, length, webauthn_policy_origin, &declared);
	if (error == 0)
		error = webauthn_bytes_byte(&declared, '\0');
	if (error != 0) {
		webauthn_bytes_release(&declared);
		if (error != EINVAL)
			return error;
		bind_console(window, BIND_CONSOLE_ERROR,
		    "Error with Permissions-Policy header: Parse of permissions policy failed because of errors reported by structured header parser.");
		return 0;
	}

	/* The window holds them in place of any earlier ones. */
	free(window->declared_policy);
	window->declared_policy = (char *)declared.data;

	/* Succeeded: the document is under its declarations. */
	return 0;
}

/* Writes the origin of a URL a Permissions-Policy names (EINVAL: it is no URL, or one of an opaque origin). */
static int
webauthn_policy_origin(
	const char *text,
	size_t length,
	struct webauthn_bytes *out)
{
	struct bind_origin origin;
	struct net_url url;
	int error;

	/* The URL, which is absolute. */
	memset(&url, 0, sizeof(url));
	error = net_url_parse(text, length, NULL, &url);
	if (error == 0)
		error = bind_origin_of_url(&url, &origin);
	net_url_release(&url);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0 || origin.kind != BIND_ORIGIN_TUPLE)
		return EINVAL;
	return webauthn_bytes_append(out, origin.text, strlen(origin.text));
}

/* Finds a window's request by number. */
static struct bind_webauthn_pending *
webauthn_find(
	struct bind_window *window,
	uint64_t id)
{
	struct bind_webauthn_pending *pending;

	for (pending = window->webauthn; pending != NULL; pending = pending->next) {
		if (pending->id == id)
			return pending;
	}
	return NULL;
}

/* Takes a request out of its window's list, where nothing finds it any more; its callback stays a root. */
static void
webauthn_pending_unlink(
	struct bind_window *window,
	struct bind_webauthn_pending *pending)
{
	struct bind_webauthn_pending **link;

	link = &window->webauthn;
	while (*link != NULL && *link != pending)
		link = &(*link)->next;
	if (*link == pending)
		*link = pending->next;
}

/* Drops the root of a request that is out of its list, and frees it. */
static void
webauthn_pending_release(
	struct vm_heap *heap,
	struct bind_webauthn_pending *pending)
{
	vm_heap_remove_root(heap, &pending->callback);
	webauthn_bytes_release(&pending->answer);
	free(pending);
}

/* Takes a request out of its window's list and frees it. */
static void
webauthn_pending_free(
	struct bind_window *window,
	struct bind_webauthn_pending *pending)
{
	webauthn_pending_unlink(window, pending);
	webauthn_pending_release(window->realm->heap, pending);
}

/* Ends a window's requests: the program is told they are over when asked, and the records go. */
void
bind_webauthn_end(
	struct bind_window *window,
	int cancel)
{
	struct bind_webauthn_pending *pending;

	while ((pending = window->webauthn) != NULL) {
		/* Out of the list first: an answer the host gives while it is told finds no request. */
		webauthn_pending_unlink(window, pending);
		if (cancel && !pending->software && !pending->starting && window->host.authenticator != NULL &&
		    window->host.authenticator->cancel != NULL)
			window->host.authenticator->cancel(window->host.context, window, pending->id);
		webauthn_pending_release(window->realm->heap, pending);
	}
}

/* The name of the DOMException of a status, with its message. */
static const char *
webauthn_status_name(
	int status,
	const char **message)
{
	switch (status) {
	case BROWSER_AUTHENTICATOR_INVALID_STATE:
		*message = "This authenticator already holds one of the credentials the relying party asked to exclude.";
		return "InvalidStateError";
	case BROWSER_AUTHENTICATOR_NOT_SUPPORTED:
		*message = "The authenticator does not support what the request asks for.";
		return "NotSupportedError";
	case BROWSER_AUTHENTICATOR_CONSTRAINT:
		*message = "No authenticator meets what the request requires.";
		return "ConstraintError";
	case BROWSER_AUTHENTICATOR_UNKNOWN:
		*message = "Talking to the authenticator failed for an unknown reason.";
		return "UnknownError";
	default:
		*message = "The request was not allowed, or its time ran out.";
		return "NotAllowedError";
	}
}

/*
 * Makes the record of an answer from the host's: the error, or the credential's ID, the authenticator data, the
 * signature and the rest, assembled as the specification asks (a U2F answer into the data of CTAP2, the attestation
 * "none" made of any other).  Returns 0, or ENOMEM; an answer that is wrong becomes an error in the record.
 */
static int
webauthn_answer_record(
	const struct bind_webauthn_pending *pending,
	const struct browser_authenticator_result *result,
	struct webauthn_bytes *out)
{
	struct webauthn_bytes data;
	struct webauthn_bytes object;
	struct webauthn_bytes signature;
	const unsigned char *id;
	const unsigned char *expected;
	const unsigned char *auth_data;
	size_t id_length;
	size_t auth_length;
	const char *message;
	const char *name;
	unsigned char flag;
	int error;
	int u2f;

	if (result->status != BROWSER_AUTHENTICATOR_OK) {
		name = webauthn_status_name((int)result->status, &message);
		return webauthn_failure(out, name, message);
	}
	u2f = result->form == BROWSER_AUTHENTICATOR_FORM_U2F;
	webauthn_bytes_init(&data);
	webauthn_bytes_init(&object);
	webauthn_bytes_init(&signature);
	id = result->credential_id;
	id_length = result->credential_id_length;
	auth_data = NULL;
	auth_length = 0;
	error = 0;
	expected = pending->rp_hash;

	if (!pending->create) {
		/* The credential: the one the host says, else the only one the page allowed. */
		if (id == NULL && pending->single_id_length != 0) {
			id = pending->single_id;
			id_length = pending->single_id_length;
		}
		if (u2f) {
			/* The data a U2F answer stands for: the application parameter, the flags, the counter. */
			if (result->u2f_signature == NULL || result->u2f_signature_length == 0 || id == NULL) {
				webauthn_bytes_release(&data);
				return webauthn_failure(out, "UnknownError", "The authenticator's answer is not complete.");
			}
			webauthn_bytes_append(&data, "", 0);
			data.data = malloc(WEBAUTHN_AUTH_DATA_BASE);
			if (data.data == NULL)
				return ENOMEM;
			data.capacity = WEBAUTHN_AUTH_DATA_BASE;
			data.length = WEBAUTHN_AUTH_DATA_BASE;
			webauthn_u2f_auth_data(result->appid_used && pending->has_appid ? pending->appid_hash : pending->rp_hash, result->u2f_presence,
			    result->u2f_counter, data.data);
			auth_data = data.data;
			auth_length = data.length;
			webauthn_bytes_append(&signature, result->u2f_signature, result->u2f_signature_length);
		} else {
			auth_data = result->authenticator_data;
			auth_length = result->authenticator_data_length;
			if (auth_data == NULL || auth_length < WEBAUTHN_AUTH_DATA_BASE || result->signature == NULL || id == NULL) {
				webauthn_bytes_release(&data);
				return webauthn_failure(out, "UnknownError", "The authenticator's answer is not complete.");
			}
			webauthn_bytes_append(&signature, result->signature, result->signature_length);
			if (result->appid_used && pending->has_appid)
				expected = pending->appid_hash;
			if (memcmp(auth_data, expected, 32) != 0) {
				webauthn_bytes_release(&data);
				webauthn_bytes_release(&signature);
				return webauthn_failure(out, "NotAllowedError", "The authenticator's answer is for another relying party.");
			}
		}
		webauthn_item(out, WA_OUT_CREDENTIAL_ID, id, id_length);
		webauthn_item(out, WA_OUT_AUTH_DATA, auth_data, auth_length);
		webauthn_item(out, WA_OUT_SIGNATURE, signature.data, signature.length);
		if (result->user_handle != NULL && result->user_handle_length != 0)
			webauthn_item(out, WA_OUT_USER_HANDLE, result->user_handle, result->user_handle_length);
		if (result->appid_used && pending->has_appid) {
			flag = 1;
			webauthn_item(out, WA_OUT_APPID_USED, &flag, 1);
		}
	} else {
		/* A registration: the data and the attestation object. */
		if (u2f) {
			if (result->credential_id == NULL || result->u2f_public_key == NULL || result->u2f_certificate == NULL ||
			    result->u2f_signature == NULL) {
				return webauthn_failure(out, "UnknownError", "The authenticator's answer is not complete.");
			}
			error = webauthn_u2f_attestation(pending->rp_hash, result->u2f_public_key, result->credential_id, result->credential_id_length,
			    result->u2f_certificate, result->u2f_certificate_length, result->u2f_signature, result->u2f_signature_length, &object, &data);
			if (error == EINVAL)
				return webauthn_failure(out, "UnknownError", "The authenticator's answer is not valid.");
			if (error != 0)
				return error;
			auth_data = data.data;
			auth_length = data.length;
			if (pending->attestation == BROWSER_AUTHENTICATOR_ATTESTATION_NONE) {
				webauthn_bytes_release(&object);
				webauthn_attestation_object("none", NULL, 0, auth_data, auth_length, &object);
			}
		} else {
			if (result->authenticator_data == NULL || result->authenticator_data_length < WEBAUTHN_AUTH_DATA_BASE) {
				return webauthn_failure(out, "UnknownError", "The authenticator's answer is not complete.");
			}
			webauthn_bytes_append(&data, result->authenticator_data, result->authenticator_data_length);
			if (data.error != 0)
				return data.error;
			auth_data = data.data;
			auth_length = data.length;
			if (memcmp(auth_data, pending->rp_hash, 32) != 0) {
				webauthn_bytes_release(&data);
				return webauthn_failure(out, "NotAllowedError", "The authenticator's answer is for another relying party.");
			}
			if (pending->attestation == BROWSER_AUTHENTICATOR_ATTESTATION_NONE || result->attestation_format == NULL) {
				webauthn_auth_data_anonymous(data.data, data.length);
				webauthn_attestation_object("none", NULL, 0, data.data, data.length, &object);
			} else {
				webauthn_attestation_object(result->attestation_format, result->attestation_statement,
				    result->attestation_statement_length, data.data, data.length, &object);
			}
		}
		if (id == NULL && webauthn_auth_data_credential_id(auth_data, auth_length, &id, &id_length) != 0) {
			webauthn_bytes_release(&data);
			webauthn_bytes_release(&object);
			return webauthn_failure(out, "UnknownError", "The authenticator's answer is not valid.");
		}
		webauthn_item(out, WA_OUT_CREDENTIAL_ID, id, id_length);
		webauthn_item(out, WA_OUT_AUTH_DATA, auth_data, auth_length);
		webauthn_item(out, WA_OUT_ATTESTATION, object.data, object.length);
		flag = (unsigned char)(result->transports & 0xffU);
		webauthn_item(out, WA_OUT_TRANSPORTS, &flag, 1);
		if (pending->credential_properties && result->resident_key != BROWSER_AUTHENTICATOR_OPTION_UNSET) {
			flag = result->resident_key == BROWSER_AUTHENTICATOR_OPTION_TRUE ? 2U : 1U;
			webauthn_item(out, WA_OUT_RK, &flag, 1);
		}
	}
	flag = (unsigned char)result->attachment;
	webauthn_item(out, WA_OUT_ATTACHMENT, &flag, 1);
	error = out->error;
	webauthn_bytes_release(&data);
	webauthn_bytes_release(&object);
	webauthn_bytes_release(&signature);
	return error;
}

/* Makes the script's ArrayBuffer of a record. */
static int
webauthn_record_value(
	struct vm_realm *realm,
	const struct webauthn_bytes *record,
	vm_value *value)
{
	return js_typed_buffer_from(realm, record->data, record->length, value);
}

/*
 * The host's answer to a request: when the host is still starting it the answer is kept for webauthnBegin to return;
 * else the script's callback is called with the record, and the request is over.
 */
int
bind_webauthn_complete(
	struct bind_window *window,
	uint64_t id,
	const struct browser_authenticator_result *result)
{
	struct bind_webauthn_pending *pending;
	struct webauthn_bytes record;
	struct vm_realm *realm;
	vm_value argument;
	vm_value returned;
	vm_value callback;
	int status;
	size_t mark;
	int error;

	/* A host that answers while it starts the request does not know its number to the engine yet: it is the one starting. */
	pending = webauthn_find(window, id);
	if (pending == NULL) {
		for (pending = window->webauthn; pending != NULL && !pending->starting; pending = pending->next)
			;
		if (pending != NULL)
			pending->id = id;
	}
	if (pending == NULL || pending->done || window->detached)
		return ENOENT;

	/* The record of the answer. */
	webauthn_bytes_init(&record);
	error = webauthn_answer_record(pending, result, &record);
	if (error != 0) {
		webauthn_bytes_release(&record);
		return error;
	}

	/* While the host starts it, the request is not the script's yet. */
	if (pending->starting) {
		webauthn_bytes_release(&pending->answer);
		pending->answer = record;
		pending->done = 1;
		return 0;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &argument);
	vm_pin_local(window->realm->heap, &callback);
	vm_pin_local(window->realm->heap, &returned);

	/*
	 * Else the script's callback, then the microtasks it queued.  The request leaves the list first: the script the
	 * callback runs may abort it or take its own frame away, which would free a request still listed.  The callback
	 * stays a root until it returned.
	 */
	webauthn_pending_unlink(window, pending);
	realm = window->realm;
	callback = vm_value_cell(pending->callback);
	status = webauthn_record_value(realm, &record, &argument);
	webauthn_bytes_release(&record);
	if (status == 0) {
		status = vm_call(realm, callback, VM_VALUE_UNDEFINED, &argument, 1, &returned);
		status = bind_callback_status(window, status, "a security key callback");
	} else if (status == VM_THROWN) {
		realm->exception = VM_VALUE_UNDEFINED;
		status = ENOMEM;
	}
	webauthn_pending_release(realm->heap, pending);
	if (status == 0)
		status = bind_checkpoint(window);

	/* Gives the slots back. */
	vm_pin_leave(window->realm->heap, mark);

	return status;
}

/* webauthnCancel(id). */
static int
webauthn_native_cancel(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_webauthn_pending *pending;
	struct bind_window *window;
	vm_value argument;
	double number;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	argument = js_argument(args, count, 0);
	status = vm_to_number(realm, argument, &number);
	if (status != 0)
		return status;
	pending = webauthn_find(window, (uint64_t)number);
	if (pending == NULL)
		return 0;
	/* Out of the list first: an answer the host gives while it is told finds no request. */
	webauthn_pending_unlink(window, pending);
	if (!pending->software && !pending->starting && window->host.authenticator != NULL && window->host.authenticator->cancel != NULL)
		window->host.authenticator->cancel(window->host.context, window, pending->id);
	webauthn_pending_release(window->realm->heap, pending);
	return 0;
}

/*
 * webauthnBegin(kind, request, callback): see the top of the file.
 */
static int
webauthn_native_begin(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct browser_authenticator_request request;
	struct webauthn_virtual_answer answer;
	struct webauthn_options options;
	struct bind_webauthn_pending *pending;
	struct bind_window *window;
	struct webauthn_bytes out;
	struct webauthn_bytes client_data;
	struct wb_buffer top_origin;
	struct net_url url;
	unsigned char *bytes;
	size_t length;
	const char *refusal;
	const char *rp_id;
	const char *origin;
	char *text;
	uint32_t id32;
	size_t index;
	size_t json_length;
	vm_value callback;
	int create;
	int check;
	unsigned permission;
	int activated;
	int cross_origin;
	int software;
	int supported;
	int status;
	int error;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	callback = js_argument(args, count, 2);
	if (!vm_value_is_callable(callback))
		return vm_throw_type_error(realm, "A WebAuthn request needs a callback.");
	create = (int)vm_value_as_int32(js_argument(args, count, 0)) == 1;
	check = (int)vm_value_as_int32(js_argument(args, count, 0)) == 2;
	bytes = NULL;
	length = 0;
	if (!js_typed_bytes(js_argument(args, count, 1), &bytes, &length))
		return vm_throw_type_error(realm, "A WebAuthn request is bytes.");

	/* The request's record. */
	webauthn_bytes_init(&out);
	wb_buffer_init(&top_origin);
	memset(&url, 0, sizeof(url));
	webauthn_bytes_init(&client_data);
	pending = NULL;
	status = 0;
	error = webauthn_parse(bytes, length, &options);
	if (error == ENOMEM)
		status = ENOMEM;
	if (error == EINVAL) {
		webauthn_failure(&out, "TypeError", "The request is not valid.");
		goto done;
	}
	if (status != 0)
		goto done;
	if (!webauthn_available(window)) {
		webauthn_failure(&out, "NotSupportedError", "No authenticator is available.");
		goto done;
	}

	/* The permissions policy: the specification asks it before the origin. */
	permission = create ? BIND_PERMISSION_CREDENTIALS_CREATE : BIND_PERMISSION_CREDENTIALS_GET;
	error = webauthn_permission(window, permission, &cross_origin, &top_origin, &refusal);
	if (error != 0) {
		status = error;
		goto done;
	}
	if (refusal != NULL && !check) {
		webauthn_failure(&out, "NotAllowedError", refusal);
		goto done;
	}

	/* A conditional registration, which only checks here, is not for a frame of another origin. */
	if (check && cross_origin) {
		webauthn_failure(&out, "NotAllowedError", "A conditional registration is not for a frame of another origin.");
		goto done;
	}

	/* A registration in a frame of another origin needs the user's activation, which it uses up. */
	activated = 1;
	if (create && cross_origin)
		activated = bind_window_activation_take(window, 1);
	if (!activated) {
		webauthn_failure(&out, "NotAllowedError", "A registration in a frame of another origin needs a user's activation.");
		goto done;
	}

	/* The origin of the document (a blank one's is its parent's): a web origin, in a secure context. */
	origin = bind_window_origin(window)->text;
	error = EINVAL;
	if (bind_window_origin(window)->kind == BIND_ORIGIN_TUPLE)
		error = net_url_parse(origin, strlen(origin), NULL, &url);
	if (error == ENOMEM) {
		status = ENOMEM;
		goto done;
	}
	if (error != 0 || url.host == NULL) {
		webauthn_failure(&out, "NotAllowedError", "The origin of the document is not valid for WebAuthn.");
		goto done;
	}
	if (window->insecure) {
		webauthn_failure(&out, "SecurityError", "WebAuthn needs a secure context.");
		goto done;
	}

	/* The relying party's ID: the page's host, or a registrable domain suffix of it. */
	rp_id = options.rp_id != NULL ? options.rp_id : url.host;
	if (!webauthn_host_is_domain(url.host)) {
		webauthn_failure(&out, "SecurityError", "The host of this page is not a domain a relying party can have.");
		goto done;
	}
	if (!webauthn_rp_id_valid(rp_id, url.host)) {
		webauthn_failure(&out, "SecurityError", "The relying party ID is neither the domain of this page nor a registrable suffix of it.");
		goto done;
	}

	if (check)
		goto done;

	/* The appid extension (a get). */
	if (!create && options.appid != NULL) {
		if (strcmp(url.scheme, "https") != 0 || !webauthn_appid_allowed(options.appid, url.host, rp_id)) {
			webauthn_failure(&out, "SecurityError", "The appid is not allowed for this origin.");
			goto done;
		}
	}

	/* The algorithms of a registration: the page's, or the two it gets by default; those the engine passes on. */
	if (create) {
		if (options.algorithm_count == 0) {
			options.algorithms[0] = WEBAUTHN_ALG_ES256;
			options.algorithms[1] = WEBAUTHN_ALG_RS256;
			options.algorithm_count = 2;
		}
		supported = 0;
		for (index = 0; index < options.algorithm_count; index++) {
			if (options.algorithms[index] == WEBAUTHN_ALG_ES256 || options.algorithms[index] == WEBAUTHN_ALG_EDDSA ||
			    options.algorithms[index] == WEBAUTHN_ALG_RS256)
				supported = 1;
		}
		if (!supported) {
			webauthn_failure(&out, "NotSupportedError", "None of the algorithms asked for is supported.");
			goto done;
		}
	}

	/* The client data and its hash. */
	json_length = webauthn_client_data_json(NULL, 0, create ? "webauthn.create" : "webauthn.get", options.challenge, options.challenge_length,
	    origin, cross_origin, cross_origin ? wb_buffer_string(&top_origin) : NULL);
	text = malloc(json_length + 1U);
	if (json_length == 0 || text == NULL) {
		free(text);
		status = ENOMEM;
		goto done;
	}
	webauthn_client_data_json(text, json_length, create ? "webauthn.create" : "webauthn.get", options.challenge, options.challenge_length,
	    origin, cross_origin, cross_origin ? wb_buffer_string(&top_origin) : NULL);
	webauthn_bytes_append(&client_data, text, json_length);
	free(text);

	/* The request for the host. */
	memset(&request, 0, sizeof(request));
	request.operation = create ? BROWSER_AUTHENTICATOR_CREATE : BROWSER_AUTHENTICATOR_GET;
	request.rp_id = rp_id;
	request.rp_name = options.rp_name;
	request.origin = origin;
	request.top_origin = cross_origin ? wb_buffer_string(&top_origin) : NULL;
	request.cross_origin = cross_origin;
	request.client_data_json = client_data.data;
	request.client_data_json_length = client_data.length;
	webauthn_sha256(client_data.data, client_data.length, request.client_data_hash);
	request.credentials = options.credentials;
	request.credential_count = options.credential_count;
	request.user_verification = (enum browser_authenticator_requirement)options.user_verification;
	request.resident_key = (enum browser_authenticator_requirement)options.resident_key;
	request.user_verification_option = BROWSER_AUTHENTICATOR_OPTION_UNSET;
	if (options.user_verification == BROWSER_AUTHENTICATOR_REQUIRED)
		request.user_verification_option = BROWSER_AUTHENTICATOR_OPTION_TRUE;
	else if (options.user_verification == BROWSER_AUTHENTICATOR_DISCOURAGED)
		request.user_verification_option = BROWSER_AUTHENTICATOR_OPTION_FALSE;
	request.resident_key_option = BROWSER_AUTHENTICATOR_OPTION_UNSET;
	if (create && options.resident_key == BROWSER_AUTHENTICATOR_REQUIRED)
		request.resident_key_option = BROWSER_AUTHENTICATOR_OPTION_TRUE;
	else if (create && options.resident_key == BROWSER_AUTHENTICATOR_DISCOURAGED)
		request.resident_key_option = BROWSER_AUTHENTICATOR_OPTION_FALSE;
	request.attachment = (enum browser_authenticator_attachment)options.attachment;
	request.attestation = (enum browser_authenticator_attestation)options.attestation;
	request.algorithms = options.algorithms;
	request.algorithm_count = create ? options.algorithm_count : 0;
	request.user_id = options.user_id;
	request.user_id_length = options.user_id_length;
	request.user_name = options.user_name;
	request.user_display_name = options.user_display_name;
	request.appid = create ? NULL : options.appid;
	request.timeout_ms = options.has_timeout ? options.timeout : WEBAUTHN_TIMEOUT_DEFAULT;
	if (request.timeout_ms < WEBAUTHN_TIMEOUT_MIN)
		request.timeout_ms = WEBAUTHN_TIMEOUT_MIN;
	if (request.timeout_ms > WEBAUTHN_TIMEOUT_MAX)
		request.timeout_ms = WEBAUTHN_TIMEOUT_MAX;
	request.credential_properties = create && options.credential_properties;

	/* The record of the request under way, its callback a root. */
	pending = calloc(1, sizeof(*pending));
	if (pending == NULL) {
		status = ENOMEM;
		goto done;
	}
	pending->window = window;
	pending->callback = vm_value_as_cell(callback);
	status = vm_heap_add_root(realm->heap, &pending->callback);
	if (status != 0) {
		free(pending);
		pending = NULL;
		goto done;
	}
	pending->next = window->webauthn;
	window->webauthn = pending;
	pending->create = create;
	pending->attestation = options.attestation;
	pending->credential_properties = request.credential_properties;
	webauthn_sha256(rp_id, strlen(rp_id), pending->rp_hash);
	if (!create && options.appid != NULL) {
		pending->has_appid = 1;
		webauthn_sha256(options.appid, strlen(options.appid), pending->appid_hash);
	}
	if (!create && options.credential_count == 1U && options.credentials[0].id_length <= sizeof(pending->single_id)) {
		memcpy(pending->single_id, options.credentials[0].id, options.credentials[0].id_length);
		pending->single_id_length = options.credentials[0].id_length;
	}

	/* The host, or the tests' software authenticator, takes it. */
	software = webauthn_virtual_enabled();
	pending->software = software;
	pending->starting = 1;
	if (software) {
		request.id = ++window->next_webauthn;
		pending->id = request.id;
		error = webauthn_virtual_handle(&request, &answer);
		if (error == 0) {
			error = webauthn_answer_record(pending, &answer.result, &pending->answer);
			pending->done = error == 0;
			webauthn_virtual_release(&answer);
		} else if (error == 1) {
			error = 0;
		}
	} else {
		error = window->host.authenticator->start(window->host.context, window, &request);
		pending->id = request.id;
	}
	pending->starting = 0;
	if (error == ENOMEM) {
		status = ENOMEM;
		goto done;
	}
	if (error != 0) {
		webauthn_failure(&out, "NotAllowedError", "The request was not allowed, or its time ran out.");
		goto done;
	}

	/* The record the script gets: the request's number and client data, and an answer that came at once. */
	id32 = (uint32_t)pending->id;
	{
		unsigned char number[4] = { (unsigned char)(id32 >> 24), (unsigned char)(id32 >> 16), (unsigned char)(id32 >> 8), (unsigned char)id32 };

		webauthn_item(&out, WA_OUT_ID, number, 4);
	}
	webauthn_item(&out, WA_OUT_CLIENT_DATA, client_data.data, client_data.length);
	if (pending->done) {
		webauthn_item(&out, WA_OUT_IMMEDIATE, pending->answer.data, pending->answer.length);
		webauthn_pending_free(window, pending);
		pending = NULL;
	}

done:
	/* A request that failed before it was the host's goes; the host's own is the script's from here. */
	if (pending != NULL && (status != 0 || (out.length != 0 && out.data[0] == WA_OUT_ERROR_NAME)))
		webauthn_pending_free(window, pending);
	webauthn_options_release(&options);
	wb_buffer_release(&top_origin);
	net_url_release(&url);
	webauthn_bytes_release(&client_data);
	if (status == 0 && out.error != 0)
		status = out.error;
	if (status == 0)
		status = webauthn_record_value(realm, &out, result);
	webauthn_bytes_release(&out);
	return status;
}
