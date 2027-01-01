/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Content-Security-Policy of a document: the policies its response (and its meta elements, and its parent) gave,
 * and the checks of what the document does against them.
 *
 * A policy is read once, into a table of the directives that govern what a document does (the sources of its
 * scripts and styles, the places it fetches from, the base URL and the form targets it may use).  A check names an
 * action by its kind and its URL or its inline text; the policies answer whether the action is allowed.  A violation
 * is written to the console and told to the page as a securitypolicyviolation event; a policy that only reports
 * (Content-Security-Policy-Report-Only) never stops the action.  The source expressions are matched by
 * bind_csp_list_matches, which the frame-ancestors check shares.
 *
 * Nothing is sent to a report-uri: a report is the console's line and the event, and nothing more.
 */

#include "bind/internal.h"
#include "bind/webauthn-core.h"
#include "js/js.h"
#include "net/net.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The largest port number. */
#define CSP_PORT_MAX		65535L

/* How many characters of an inline source the event's sample holds. */
#define CSP_SAMPLE_LENGTH	40U

/* How many values the fields of one violation event, its target, its fields' array and its arguments' array make. */
#define CSP_EVENT_VALUES	15U

/* The directives a policy keeps (the ones that govern an action a check names). */
enum csp_directive {
	CSP_DEFAULT,
	CSP_SCRIPT,
	CSP_SCRIPT_ELEM,
	CSP_SCRIPT_ATTR,
	CSP_STYLE,
	CSP_STYLE_ELEM,
	CSP_STYLE_ATTR,
	CSP_IMG,
	CSP_FONT,
	CSP_MEDIA,
	CSP_CONNECT,
	CSP_OBJECT,
	CSP_FRAME,
	CSP_CHILD,
	CSP_WORKER,
	CSP_BASE,
	CSP_FORM,
	CSP_TRUSTED_TYPES,
	CSP_REQUIRE_TRUSTED,
	CSP_COUNT
};

/* What a directive's source list says besides its host and scheme expressions (the keywords and the nonce and hash sources). */
#define CSP_UNSAFE_INLINE	0x01U
#define CSP_UNSAFE_EVAL		0x02U
#define CSP_UNSAFE_HASHES	0x04U
#define CSP_STRICT_DYNAMIC	0x08U
#define CSP_REPORT_SAMPLE	0x10U
#define CSP_HAS_NONCE		0x20U
#define CSP_HAS_HASH		0x40U
#define CSP_FOR_SCRIPT		0x80U
#define CSP_WASM_UNSAFE_EVAL	0x100U

/* The longest chain of directives that answer one kind of action (the first one the policy has decides). */
#define CSP_CHAIN_MAX		4

/*
 * One directive of a policy: its text as the policy gave it (name and source list; NULL when the policy has none),
 * how long its name is, and the keywords its source list holds.
 */
struct csp_entry {
	char *text;
	size_t name_length;
	unsigned flags;
};

/*
 * One policy a window is under: its text, whether it only reports, whether a meta element gave it, whether it sends
 * the document's requests in the clear over a secure connection instead (upgrade-insecure-requests), the URL that
 * 'self' stands for (the response's, or the document's for a meta element), and its directives.  A frame that
 * inherits a policy gets a copy made from its text; the copy keeps the 'self' of the document that gave it.
 */
struct bind_csp_policy {
	char *source;
	int report_only;
	int from_meta;
	int upgrades;
	char *self;
	struct csp_entry entries[CSP_COUNT];
};

/*
 * What a kind of action is called to a page (the violated directive of its event) and the directives that answer it,
 * the first the policy has deciding, the end of the chain marked by -1.
 */
struct csp_kind {
	const char *name;
	int chain[CSP_CHAIN_MAX];
};

/* Policies read ahead of the document they govern, which no window holds: nothing is told of them. */
struct bind_csp_set {
	struct bind_csp_policy **policies;
	size_t count;
};

/*
 * The state of one check: the request, the URL parsed and the nonce and the digests of the inline text made when a
 * policy first needs them.
 */
struct csp_check {
	struct bind_window *window;
	const struct bind_csp_request *request;
	struct net_url url;
	int url_parsed;
	int url_valid;
	struct wb_buffer nonce;
	int nonce_read;
	struct wb_buffer utf8;
	int utf8_made;
	char digest[3][100];
	int digest_made[3];
	/* Whether the policy last decided let the action in by a nonce or by 'strict-dynamic'. */
	int via_trust;
};

/*
 * The values of one violation event while they are being made: the collector sees them through the tracer, so a
 * value made earlier survives the allocation of the next.
 */
struct csp_event_values {
	vm_value values[CSP_EVENT_VALUES];
	size_t filled;
};

/* The names of the directives a policy keeps, in the order of enum csp_directive. */
static const char *const csp_names[CSP_COUNT] = {
	"default-src", "script-src", "script-src-elem", "script-src-attr", "style-src", "style-src-elem", "style-src-attr",
	"img-src", "font-src", "media-src", "connect-src", "object-src", "frame-src", "child-src", "worker-src",
	"base-uri", "form-action", "trusted-types", "require-trusted-types-for"
};

/*
 * The directives that are known and need nothing here: a report's, the upgrades' (a mark of the policy), the ones for
 * workers, manifests and the like that this engine has no use for, and frame-ancestors and sandbox, which the
 * navigation reads from the headers itself.
 */
static const char *const csp_ignored[] = {
	"report-uri", "report-to", "upgrade-insecure-requests",
	"block-all-mixed-content", "manifest-src", "prefetch-src", "navigate-to", "fenced-frame-src",
	"plugin-types", "require-sri-for", "webrtc", "frame-ancestors", "sandbox", NULL
};

/* The directives a meta element's policy may not have (they are ignored, with a note on the console). */
static const char *const csp_meta_ignored[] = {
	"report-uri", "frame-ancestors", "sandbox", NULL
};

/* What each kind of action is called and which directives answer it, in the order of enum bind_csp_kind. */
static const struct csp_kind csp_kinds[] = {
	{ "script-src-elem", { CSP_SCRIPT_ELEM, CSP_SCRIPT, CSP_DEFAULT, -1 } },
	{ "script-src-attr", { CSP_SCRIPT_ATTR, CSP_SCRIPT, CSP_DEFAULT, -1 } },
	{ "script-src", { CSP_SCRIPT, CSP_DEFAULT, -1, -1 } },
	{ "style-src-elem", { CSP_STYLE_ELEM, CSP_STYLE, CSP_DEFAULT, -1 } },
	{ "style-src-attr", { CSP_STYLE_ATTR, CSP_STYLE, CSP_DEFAULT, -1 } },
	{ "img-src", { CSP_IMG, CSP_DEFAULT, -1, -1 } },
	{ "font-src", { CSP_FONT, CSP_DEFAULT, -1, -1 } },
	{ "media-src", { CSP_MEDIA, CSP_DEFAULT, -1, -1 } },
	{ "connect-src", { CSP_CONNECT, CSP_DEFAULT, -1, -1 } },
	{ "object-src", { CSP_OBJECT, CSP_DEFAULT, -1, -1 } },
	{ "frame-src", { CSP_FRAME, CSP_CHILD, CSP_DEFAULT, -1 } },
	{ "base-uri", { CSP_BASE, -1, -1, -1 } },
	{ "form-action", { CSP_FORM, -1, -1, -1 } },
	{ "script-src-elem", { CSP_SCRIPT_ELEM, CSP_SCRIPT, CSP_DEFAULT, -1 } },
	{ "trusted-types", { CSP_TRUSTED_TYPES, -1, -1, -1 } },
	{ "require-trusted-types-for", { CSP_REQUIRE_TRUSTED, -1, -1, -1 } },
	{ "worker-src", { CSP_WORKER, CSP_CHILD, CSP_SCRIPT, CSP_DEFAULT } },
	{ "script-src", { CSP_SCRIPT, CSP_DEFAULT, -1, -1 } }
};

static int csp_lower(int c);
static int csp_is_space(int c);
static int csp_equal(const char *text, size_t length, const char *literal);
static int csp_equal_text(const char *left, size_t left_length, const char *right, size_t right_length);
static int csp_prefix(const char *text, size_t length, const char *prefix);
static void csp_trim(const char **start, const char **end);
static int csp_scheme_valid(const char *text, size_t length);
static int csp_scheme_match(const char *wanted, size_t wanted_length, const char *scheme);
static int csp_effective_port(const struct net_url *url);
static int csp_host_matches(const char *pattern, size_t pattern_length, const char *host);
static int csp_port_matches(const char *port, size_t port_length, const struct net_url *url);
static int csp_path_matches(const char *expression, size_t length, const struct net_url *url, int redirected);
static int csp_host_source_matches(const char *expression, size_t length, const struct net_url *url, const struct net_url *self, int redirected);
static int csp_self_matches(const struct net_url *url, const struct net_url *self);
static int csp_expression_matches(const char *expression, size_t length, const struct net_url *url, const struct net_url *self, int redirected);
static int csp_next_token(const char **cursor, const char *end, const char **token, size_t *token_length);
static unsigned csp_scan_flags(const char *list, size_t length);
static int csp_directive_index(const char *name, size_t length);
static const char *csp_meta_forbidden(const char *name, size_t length);
static int csp_meta_self(const struct bind_window *window, struct wb_buffer *self);
static void csp_policy_free(struct bind_csp_policy *policy);
static int csp_console(struct bind_window *window, int level, const char *first, const char *second, const char *third);
static int csp_parse(struct bind_window *window, const char *text, size_t length, int report_only, int from_meta, const char *self, struct bind_csp_policy **out);
static int csp_upgrade_url(struct wb_buffer *url);
static int csp_append(struct bind_csp_policy ***table, size_t *count, struct bind_csp_policy *policy);
static void csp_govern(struct bind_window *window);
static int csp_requires_trusted(const struct bind_window *window);
static int csp_styles_walk(struct dom_node *node);
static int csp_carry_text(const char *text, struct wb_buffer *out);
static int csp_add_value(struct bind_window *window, struct bind_csp_policy ***table, size_t *table_count, const char *text, size_t length, int report_only, int from_meta, const char *self);
static int csp_list_nonce(const char *list, size_t length, const char *nonce, size_t nonce_length);
static const char *csp_list(const struct csp_entry *entry, size_t *length);
static int csp_hop_lines(const struct bind_csp_policy *policy, const struct csp_entry *entry, struct wb_buffer *out);
static int csp_self_url(const struct bind_csp_policy *policy, struct net_url *self);
static int csp_request_url(struct csp_check *check);
static int csp_element_nonce(struct csp_check *check);
static int csp_slot_nonce(struct csp_check *check, int *found);
static int csp_check_run(struct bind_window *window, const struct bind_csp_request *request, int *allowed, struct wb_buffer *directive, int *trusted);
static int csp_digest(struct csp_check *check, int algorithm, const char **digest);
static int csp_nonce_matches(struct csp_check *check, const char *list, size_t length, int *matches);
static int csp_hash_matches(struct csp_check *check, const char *list, size_t length, int *matches);
static int csp_policy_decide(struct csp_check *check, const struct bind_csp_policy *policy, const struct csp_entry *entry, int *allowed);
static int csp_pick(const struct bind_csp_policy *policy, const struct csp_kind *kind, int *position);
static void csp_policy_name_decide(const struct bind_csp_request *request, const char *list, size_t length, int *allowed);
static int csp_name_listed(const struct bind_csp_request *request, const char *token, size_t length);
static int csp_message(struct csp_check *check, const struct bind_csp_policy *policy, const struct csp_kind *kind, int position, struct wb_buffer *message);
static int csp_blocked_uri(struct csp_check *check, struct wb_buffer *out);
static int csp_report_uri(struct csp_check *check, struct wb_buffer *out);
static int csp_report_url(const struct net_url *url, int query, struct wb_buffer *out);
static int csp_report_text(const char *text, size_t length, int query, struct wb_buffer *out);
static int csp_frame_uri(struct csp_check *check, int console, struct wb_buffer *out);
static int csp_event_string(struct bind_window *window, struct csp_event_values *event, const char *text, size_t length);
static void csp_event_trace(struct vm_heap *heap, void *context);
static int csp_event_queue(struct csp_check *check, const struct bind_csp_policy *policy, const struct csp_kind *kind, const struct csp_entry *entry);
static int csp_report(struct csp_check *check, const struct bind_csp_policy *policy, const struct csp_kind *kind, int position);
static void csp_check_open(struct csp_check *check, struct bind_window *window, const struct bind_csp_request *request);
static void csp_check_close(struct csp_check *check);

/*
 * Reads the policies of one Content-Security-Policy header value into a window.
 *
 * The value may hold several policies split by commas; each becomes a policy of its own, which only reports when
 * report_only is set.  from_meta says a meta element gave it, so the directives a meta element may not carry are
 * dropped.  self is the URL that 'self' stands for.  A policy with no directive that a check uses is not kept.
 * Returns 0, or ENOMEM.
 */
int
bind_csp_add(
	struct bind_window *window,
	const char *text,
	size_t length,
	int report_only,
	int from_meta,
	const char *self)
{
	int error;

	/* Each policy of the value goes to the window's table. */
	error = csp_add_value(window, &window->csp, &window->csp_count, text, length, report_only, from_meta, self);
	if (error != 0)
		return error;

	/* A document under a policy asks it of its style attributes. */
	csp_govern(window);

	/* Succeeded: the policies of the value are the window's. */
	return 0;
}

/* Reads each policy of one header value into a table, telling the window's console (NULL: none) of their mistakes. */
static int
csp_add_value(
	struct bind_window *window,
	struct bind_csp_policy ***table,
	size_t *table_count,
	const char *text,
	size_t length,
	int report_only,
	int from_meta,
	const char *self)
{
	struct bind_csp_policy *policy;
	const char *cursor;
	const char *end;
	const char *stop;
	const char *start;
	const char *finish;
	const char *diagnostic;
	int error;

	/*
	 * A diagnostic switch for judging a page that the policy broke by mistake: with BROWSER_CSP=report every policy
	 * only reports, as if it came from Content-Security-Policy-Report-Only.
	 */
	diagnostic = getenv("BROWSER_CSP");
	if (diagnostic != NULL && strcmp(diagnostic, "report") == 0)
		report_only = 1;

	/* Goes through the policies the value holds, one at a time. */
	cursor = text;
	end = text + length;
	while (cursor <= end) {
		stop = memchr(cursor, ',', (size_t)(end - cursor));
		if (stop == NULL)
			stop = end;
		start = cursor;
		finish = stop;
		csp_trim(&start, &finish);
		cursor = stop + 1;
		if (finish == start)
			continue;

		/* Reads the policy; one that holds no directive of use is dropped. */
		policy = NULL;
		error = csp_parse(window, start, (size_t)(finish - start), report_only, from_meta, self, &policy);
		if (error != 0)
			return error;
		if (policy == NULL)
			continue;

		/* The table keeps it. */
		error = csp_append(table, table_count, policy);
		if (error != 0) {
			csp_policy_free(policy);
			return error;
		}
	}

	/* Succeeded: the policies of the value are in the table. */
	return 0;
}

/*
 * Adds the policies of one Content-Security-Policy value to a set read ahead of its document, making the set when
 * *set is NULL.
 *
 * from_meta and self are those of bind_csp_add; the value is one that enforces (with BROWSER_CSP=report it only
 * reports, and then the set refuses nothing).  Returns 0, or ENOMEM.
 */
int
bind_csp_set_add(
	struct bind_csp_set **set,
	const char *text,
	size_t length,
	int from_meta,
	const char *self)
{
	int error;

	/* The set is made with its first value. */
	if (*set == NULL) {
		*set = calloc(1, sizeof(**set));
		if (*set == NULL)
			return ENOMEM;
	}

	/* Each policy of the value goes to the set's table. */
	error = csp_add_value(NULL, &(*set)->policies, &(*set)->count, text, length, 0, from_meta, self);
	if (error != 0)
		return error;

	/* Succeeded: the set holds the policies of the value. */
	return 0;
}

/*
 * Tells whether a set's enforced policies let a parser's resource of kind load
 * url with the nonce its tag names, as far as can be told from the tag alone.
 *
 * allowed is 0 only when some policy surely refuses it: for scripts, a hash in
 * the list may name the script's text, which is not there yet, so it allows; so
 * does a URL that cannot be read.  Nothing is told of the answer.  When rules is
 * given, an allowed resource gets in it what the redirects of its fetch are
 * asked of (empty for one that no policy asks, and for a refused one).
 * Returns 0, or ENOMEM.
 */
int
bind_csp_set_check(
	const struct bind_csp_set *set,
	enum bind_csp_kind kind_id,
	const char *url,
	const char *nonce,
	size_t nonce_length,
	int *allowed,
	struct wb_buffer *rules)
{
	const struct bind_csp_policy *policy;
	const struct csp_kind *kind;
	const struct csp_entry *entry;
	struct net_url parsed;
	struct net_url self;
	const char *list;
	size_t length;
	size_t index;
	int position;
	int picked;
	int matches;
	int takes_nonce;
	int error;

	/* No set refuses nothing. */
	*allowed = 1;
	if (set == NULL)
		return 0;

	/* A URL that cannot be read is left to the check the element makes. */
	memset(&parsed, 0, sizeof(parsed));
	error = net_url_parse(url, strlen(url), NULL, &parsed);
	if (error != 0) {
		net_url_release(&parsed);
		if (error == ENOMEM)
			return ENOMEM;
		return 0;
	}

	/* Only script and style elements can be exempted by a tag nonce. */
	takes_nonce = 0;
	if (kind_id == BIND_CSP_SCRIPT_ELEM || kind_id == BIND_CSP_STYLE_ELEM)
		takes_nonce = 1;

	/* Asks each enforced policy that has a directive for the resource kind. */
	kind = &csp_kinds[kind_id];
	error = 0;
	for (index = 0; index < set->count && *allowed; index++) {
		policy = set->policies[index];
		picked = csp_pick(policy, kind, &position);
		if (policy->report_only || !picked)
			continue;
		entry = &policy->entries[kind->chain[position]];
		list = csp_list(entry, &length);

		/* The tag's nonce lets it in; for scripts, a hash may match later and 'strict-dynamic' refuses parser scripts. */
		if (takes_nonce && (entry->flags & CSP_HAS_NONCE) != 0U) {
			matches = csp_list_nonce(list, length, nonce, nonce_length);
			if (matches)
				continue;
		}
		if (kind_id == BIND_CSP_SCRIPT_ELEM) {
			if ((entry->flags & CSP_HAS_HASH) != 0U)
				continue;
			if ((entry->flags & CSP_STRICT_DYNAMIC) != 0U) {
				*allowed = 0;
				continue;
			}
		}

		/* The list covers the URL or not. */
		error = csp_self_url(policy, &self);
		if (error != 0)
			break;
		*allowed = bind_csp_list_matches(list, length, &parsed, &self, 0);
		net_url_release(&self);

		/* The hosts that let it in are what a redirect of it is asked of. */
		if (*allowed && rules != NULL) {
			error = csp_hop_lines(policy, entry, rules);
			if (error != 0)
				break;
		}
	}
	net_url_release(&parsed);
	if (!*allowed && rules != NULL)
		wb_buffer_clear(rules);

	/* Reports a failure (memory). */
	if (error != 0)
		return error;

	/* Succeeded: the answer is in allowed. */
	return 0;
}

/*
 * Tells whether a set's enforced policies let a parser's script element load url with the nonce its tag names.
 */
int
bind_csp_set_script(
	const struct bind_csp_set *set,
	const char *url,
	const char *nonce,
	size_t nonce_length,
	int *allowed,
	struct wb_buffer *rules)
{
	int error;

	/* Delegates to the kind-parameterized pre-parse check for script elements. */
	error = bind_csp_set_check(set, BIND_CSP_SCRIPT_ELEM, url, nonce, nonce_length, allowed, rules);
	if (error != 0)
		return error;

	/* Succeeded: the answer is in allowed. */
	return 0;
}

/* Releases a set of policies read ahead (NULL: nothing). */
void
bind_csp_set_free(
	struct bind_csp_set *set)
{
	size_t index;

	/* Frees each policy, the table and the set. */
	if (set == NULL)
		return;
	for (index = 0; index < set->count; index++)
		csp_policy_free(set->policies[index]);
	free(set->policies);
	free(set);
}

/*
 * Gives a window what a meta element of its document carries in an http-equiv pragma: a Content-Security-Policy,
 * or a Refresh.
 *
 * It is called when the element goes into the document's tree and when its http-equiv or content attribute changes.
 * Each call adds the policy again, and nothing takes it away.  Only an element under a head element gives a policy; a
 * report-only pragma is refused, as the console tells.  A Refresh may be anywhere in the document (bind_refresh).
 * Returns 0, or ENOMEM.
 */
int
bind_csp_meta(
	struct bind_window *window,
	struct dom_element *meta)
{
	struct vm_string *attribute;
	struct dom_node *node;
	struct wb_buffer equiv;
	struct wb_buffer content;
	struct wb_buffer self;
	int report_only;
	int refresh;
	int error;

	/* Only a meta element in the tree of a live window's document gives a pragma. */
	if (window == NULL || window->detached || meta == NULL || !dom_element_is(&meta->node, DOM_NS_HTML, DOM_TAG_META))
		return 0;
	if (meta->node.document != window->document || dom_tree_root(&meta->node) != &window->document->node)
		return 0;

	/* The pragma is one of the two policies' or a Refresh, and the element has a content attribute. */
	attribute = dom_attribute_ascii(meta, "http-equiv");
	if (attribute == NULL)
		return 0;
	wb_buffer_init(&equiv);
	error = vm_string_to_utf8(attribute, &equiv);
	if (error != 0) {
		wb_buffer_release(&equiv);
		return error;
	}
	report_only = -1;
	if (csp_equal(wb_buffer_string(&equiv), equiv.length, "content-security-policy"))
		report_only = 0;
	else if (csp_equal(wb_buffer_string(&equiv), equiv.length, "content-security-policy-report-only"))
		report_only = 1;
	refresh = csp_equal(wb_buffer_string(&equiv), equiv.length, "refresh");
	wb_buffer_release(&equiv);
	attribute = dom_attribute_ascii(meta, "content");
	if ((report_only < 0 && !refresh) || attribute == NULL)
		return 0;
	wb_buffer_init(&content);
	error = vm_string_to_utf8(attribute, &content);
	if (error != 0) {
		wb_buffer_release(&content);
		return error;
	}

	/* A Refresh counts wherever the element is. */
	if (refresh) {
		error = bind_refresh(window, wb_buffer_string(&content), content.length);
		wb_buffer_release(&content);
		return error;
	}

	/* An element with no head element above it gives nothing. */
	for (node = meta->node.parent; node != NULL; node = node->parent) {
		if (dom_element_is(node, DOM_NS_HTML, DOM_TAG_HEAD))
			break;
	}
	if (node == NULL) {
		error = csp_console(window, BIND_CONSOLE_ERROR, "The Content Security Policy '", wb_buffer_string(&content),
		    "' was delivered via a <meta> element outside the document's <head>, which is disallowed. The policy has been ignored.");
		wb_buffer_release(&content);
		return error;
	}

	/* A policy that only reports may not come from a meta element. */
	if (report_only) {
		error = csp_console(window, BIND_CONSOLE_ERROR, "The report-only Content Security Policy '", wb_buffer_string(&content),
		    "' was delivered via a <meta> element, which is disallowed. The policy has been ignored.");
		wb_buffer_release(&content);
		return error;
	}

	/* A base element already in place was taken under the policies before this one. */
	error = bind_base_policy_settle(window);
	if (error != 0) {
		wb_buffer_release(&content);
		return error;
	}

	/* Freezes existing connected <link> elements under the policies in force before this meta policy takes effect. */
	if (window->host.links_before_meta != NULL) {
		error = window->host.links_before_meta(window->host.context, window->document, meta);
		if (error != 0) {
			wb_buffer_release(&content);
			return error;
		}
	}

	/* What 'self' stands for, then the policy itself. */
	wb_buffer_init(&self);
	error = csp_meta_self(window, &self);
	if (error == 0)
		error = bind_csp_add(window, wb_buffer_string(&content), content.length, 0, 1, self.length != 0 ? wb_buffer_string(&self) : NULL);
	wb_buffer_release(&self);
	wb_buffer_release(&content);
	return error;
}

/* Writes what 'self' stands for in a meta element's policy: the document's origin, or a local file's URL (nothing when it has none). */
static int
csp_meta_self(
	const struct bind_window *window,
	struct wb_buffer *self)
{
	struct bind_origin origin;
	struct net_url parsed;
	int error;

	/* A document whose URL names no place (about:srcdoc, about:blank, data:) has the 'self' of the one its frame is in. */
	while (window != NULL && !window->detached) {
		wb_buffer_clear(self);
		error = bind_document_url(window->document, 0, self);
		if (error != 0)
			return error;

		/* A sandbox makes the document's origin opaque, but its 'self' stays the origin of its URL. */
		origin = window->origin;
		if (origin.kind == BIND_ORIGIN_OPAQUE) {
			memset(&parsed, 0, sizeof(parsed));
			error = net_url_parse(wb_buffer_string(self), self->length, NULL, &parsed);
			if (error == 0)
				error = bind_origin_of_url(&parsed, &origin);
			net_url_release(&parsed);
			if (error == ENOMEM)
				return ENOMEM;
		}

		/* A file is its URL, which is written; a web origin replaces it. */
		if (origin.kind == BIND_ORIGIN_FILE)
			return 0;
		if (origin.kind == BIND_ORIGIN_TUPLE) {
			wb_buffer_clear(self);
			error = wb_buffer_append_string(self, origin.text);
			return error;
		}
		if (window->frame == NULL)
			break;
		window = window->frame->node.document->view;
	}

	/* None: 'self' covers nothing. */
	wb_buffer_clear(self);
	return 0;
}

/* The parser's hook for a meta element it inserted; context is the document's window. */
int
bind_csp_meta_parsed(
	void *context,
	struct dom_element *meta)
{
	return bind_csp_meta(context, meta);
}

/*
 * Asks whether the action a request describes is allowed by the window's policies.
 *
 * allowed is 0 when some policy that enforces refuses it.  A violation of any policy, a reporting one included, is
 * written to the console and queued as a securitypolicyviolation event.  directive, when given, receives the text
 * of the directive that refused (the first enforcing policy's).  Returns 0, or ENOMEM.
 */
int
bind_csp_check(
	struct bind_window *window,
	const struct bind_csp_request *request,
	int *allowed,
	struct wb_buffer *directive)
{
	int error;

	/* The check, with no interest in whether a nonce let the action in. */
	error = csp_check_run(window, request, allowed, directive, NULL);
	return error;
}

/*
 * Asks the policies of the document an element belongs to whether its style
 * attribute may give it declarations (a document's style_admitted hook).
 *
 * A document with no view (a factory's, a template's contents) is under the
 * policies of the window that made it.  A report-only policy admits it and
 * only tells of it.  Returns 0, or ENOMEM.
 */
int
bind_csp_style_attribute(
	struct dom_document *document,
	struct dom_element *element,
	const struct vm_string *text,
	int *admitted)
{
	struct bind_csp_request request;
	struct bind_window *window;
	struct wb_units units;
	int error;

	/* Without a live window under a policy, nothing refuses. */
	*admitted = 1;
	window = bind_document_window(document);
	if (window == NULL || window->detached || window->csp_count == 0)
		return 0;

	/* The attribute's text is what a hash would be of. */
	wb_units_init(&units);
	error = vm_string_append_units(text, &units);
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}

	/* Asks the policies, which tell of a violation with the element as its target. */
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_STYLE_ATTR;
	request.text = units.data;
	request.text_length = units.length;
	request.element = element;
	error = bind_csp_check(window, &request, admitted, NULL);
	wb_units_release(&units);
	if (error != 0)
		return error;

	/* Succeeded: the answer is in admitted. */
	return 0;
}

/*
 * Asks the policies of a window whether a connected <style> element may apply
 * its inline text as a style sheet.
 *
 * The text is the element's child text content, which a hash source may name.
 * A report-only policy admits it and only tells of it.  Returns 0, or ENOMEM.
 */
int
bind_csp_style_element(
	struct bind_window *window,
	struct dom_element *element,
	int *admitted)
{
	static const uint16_t empty_text[1] = { 0U };
	struct bind_csp_request request;
	struct wb_units units;
	struct vm_heap *heap;
	struct vm_cell *root;
	int error;

	/* Without a live window under a policy, nothing refuses. */
	*admitted = 1;
	if (window == NULL || window->detached || window->csp_count == 0)
		return 0;

	/* Collects the element's direct text children, whose hash a policy may match. */
	wb_units_init(&units);
	error = bind_child_text_content(&element->node, &units);
	if (error != 0) {
		wb_units_release(&units);
		*admitted = 0;
		return error;
	}

	/* Roots the element across nonce reading and violation event allocation. */
	heap = element->node.document->heap;
	root = &element->node.cell;
	error = vm_heap_add_root(heap, &root);
	if (error != 0) {
		wb_units_release(&units);
		*admitted = 0;
		return error;
	}

	/* Asks the policies, which tell of a violation with the style element as its target. */
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_STYLE_ELEM;
	request.text = units.length != 0U ? units.data : empty_text;
	request.text_length = units.length;
	request.element = element;
	error = bind_csp_check(window, &request, admitted, NULL);
	vm_heap_remove_root(heap, &root);
	wb_units_release(&units);
	if (error != 0) {
		*admitted = 0;
		return error;
	}

	/* Succeeded: the answer is in admitted. */
	return 0;
}

/*
 * Asks the policy about the style attributes of an element tree made without a
 * parser that asks them: the node, then every node after it to the end of its
 * tree, and the shadow trees and template contents of the elements on the way.
 * The caller keeps the tree alive (the walk makes VM cells).  A document under
 * no policy asks nothing.  Returns 0, or ENOMEM.
 */
int
bind_csp_styles_made(
	struct dom_node *node)
{
	int error;

	/* A document under no policy gives every style attribute its declarations. */
	if (node->document->style_admitted == NULL)
		return 0;

	/* The nodes of this tree, and the trees inside its elements. */
	error = csp_styles_walk(node);
	if (error != 0)
		return error;

	/* Succeeded: every element of the walk has the declarations the policy let it have. */
	return 0;
}

/*
 * Asks whether a script element's source (its URL, or its inline text) is allowed by the window's policies.
 *
 * url is the absolute URL of an external script and NULL for an inline one, whose text is given.  element is the
 * script element that asks (NULL for a source no element made, which is taken as the parser's).  When trusted is
 * given it is set to 1 if every enforcing policy that answered let the source in by its nonce or by 'strict-dynamic'
 * (the scripts it loads are then let in too).  Returns 0, or ENOMEM.
 */
int
bind_csp_check_script(
	struct bind_window *window,
	struct dom_element *element,
	const char *url,
	const uint16_t *text,
	size_t text_length,
	int redirected,
	int *allowed,
	int *trusted)
{
	struct bind_csp_request request;
	int error;

	/* A script element's source is a request of its own kind. */
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_SCRIPT_ELEM;
	request.url = url;
	request.redirected = redirected;
	request.text = text;
	request.text_length = text_length;
	request.element = element;
	error = csp_check_run(window, &request, allowed, NULL, trusted);
	return error;
}

/* Does the work of bind_csp_check; trusted (optional) tells whether at least one enforcing policy answered and every one that did let the action in by trust. */
static int
csp_check_run(
	struct bind_window *window,
	const struct bind_csp_request *request,
	int *allowed,
	struct wb_buffer *directive,
	int *trusted)
{
	struct csp_check check;
	const struct bind_csp_policy *policy;
	const struct csp_kind *kind;
	const struct csp_entry *entry;
	size_t index;
	size_t count;
	size_t answered;
	int position;
	int permitted;
	int picked;
	int error;

	/* A window under no policy allows everything (no policy let it in by trust). */
	*allowed = 1;
	if (trusted != NULL)
		*trusted = 1;
	if (request->by_nonce != NULL)
		*request->by_nonce = 0;
	if (window == NULL || window->csp_count == 0) {
		if (trusted != NULL)
			*trusted = 0;
		return 0;
	}

	/* Prepares the state the policies share. */
	memset(&check, 0, sizeof(check));
	check.window = window;
	check.request = request;
	wb_buffer_init(&check.nonce);
	wb_buffer_init(&check.utf8);
	kind = &csp_kinds[request->kind];
	error = 0;
	answered = 0;

	/* Asks each policy in turn: those added after the action was judged are left out when the request says so. */
	count = window->csp_count;
	if (request->policies != 0 && request->policies < count)
		count = request->policies;
	for (index = 0; index < count && error == 0; index++) {
		policy = window->csp[index];

		/* The directive that answers this kind of action; a policy that has none allows it. */
		picked = csp_pick(policy, kind, &position);
		if (!picked)
			continue;
		entry = &policy->entries[kind->chain[position]];
		if (!policy->report_only)
			answered++;

		/* Whether the directive allows it. */
		error = csp_policy_decide(&check, policy, entry, &permitted);
		if (error != 0)
			break;
		if (permitted) {
			if (check.via_trust && request->by_nonce != NULL)
				*request->by_nonce = 1;
			if (trusted != NULL && !check.via_trust && !policy->report_only)
				*trusted = 0;
			continue;
		}
		if (trusted != NULL && !policy->report_only)
			*trusted = 0;

		/* The one asking may have to ask again where the violation can be told. */
		if (request->violated != NULL)
			*request->violated = 1;

		/* A violation is told to the console and to the page, unless the request asks quietly. */
		if (!request->quiet) {
			error = csp_report(&check, policy, kind, position);
			if (error != 0)
				break;
		}

		/* Only a policy that enforces stops the action; the first one says which directive did. */
		if (policy->report_only)
			continue;
		if (directive != NULL && *allowed) {
			error = wb_buffer_append_string(directive, entry->text);
			if (error != 0)
				break;
		}
		*allowed = 0;
	}

	/* The state of the check goes. */
	if (check.url_parsed)
		net_url_release(&check.url);
	wb_buffer_release(&check.nonce);
	wb_buffer_release(&check.utf8);
	if (error != 0)
		return error;

	/* No enforcing policy answered: nothing let it in by trust. */
	if (trusted != NULL && answered == 0)
		*trusted = 0;

	/* Succeeded: allowed says what the policies decided. */
	return 0;
}

/*
 * Gives a frame's document the policies of its parent (an initial blank document and a srcdoc document are under them):
 * the first count of them (the ones it had when that many were all it had; a window's policies are only added to).
 *
 * The copies are made from the policies' text and keep the parent's 'self'.  Returns 0, or ENOMEM.
 */
int
bind_csp_inherit(
	struct bind_window *to,
	const struct bind_window *from,
	size_t count)
{
	struct bind_csp_policy *copy;
	const struct bind_csp_policy *policy;
	size_t index;
	int error;

	/* Copies each of those policies of the parent. */
	if (count > from->csp_count)
		count = from->csp_count;
	for (index = 0; index < count; index++) {
		policy = from->csp[index];
		copy = NULL;
		error = csp_parse(NULL, policy->source, strlen(policy->source), policy->report_only, policy->from_meta, policy->self, &copy);
		if (error != 0)
			return error;
		if (copy == NULL)
			continue;
		error = csp_append(&to->csp, &to->csp_count, copy);
		if (error != 0) {
			csp_policy_free(copy);
			return error;
		}
	}

	/* A document under a policy asks it of its style attributes. */
	csp_govern(to);

	/* Succeeded: the frame is under the parent's policies. */
	return 0;
}

/*
 * Tells whether the document of a URL has no response to give it policies, so that it is under those of the document
 * that started its load: a data:, blob: or about: URL.  about:srcdoc is not one, as its frame gives it its parent's.
 */
int
bind_csp_url_inherits(
	const char *url)
{
	int differs;

	/* A data: URL has no response of its own. */
	differs = strncmp(url, "data:", 5U);
	if (differs == 0)
		return 1;

	/* Nor has a blob: URL. */
	differs = strncmp(url, "blob:", 5U);
	if (differs == 0)
		return 1;

	/* Any other scheme but about: has one. */
	differs = strncmp(url, "about:", 6U);
	if (differs != 0)
		return 0;

	/* A srcdoc document is given its policies when its frame is made. */
	differs = strncmp(url, "about:srcdoc", 12U);
	if (differs == 0)
		return 0;

	/* Succeeded: any other about: document takes them. */
	return 1;
}

/*
 * Appends to a text the policies of a window, for a navigation to carry to the document it loads.
 *
 * Each policy is a line "P <r|e><m|h> <self>\t<source>": r only reports and e stops, m was given by a meta element
 * and h by a header, and self is empty for none.  A window under no policy gives the line "P" alone, which tells it
 * from a navigation that carried nothing.  The other readers of a navigation's rules skip these lines.  Returns 0, or
 * ENOMEM.
 */
int
bind_csp_carry(
	const struct bind_window *from,
	struct wb_buffer *out)
{
	const struct bind_csp_policy *policy;
	size_t index;
	char disposition;
	char origin;
	int error;

	/* A window under no policy says so. */
	if (from->csp_count == 0) {
		error = wb_buffer_append_string(out, "P\n");
		if (error != 0)
			return error;
		return 0;
	}

	/* Writes the line of each policy. */
	for (index = 0; index < from->csp_count; index++) {
		policy = from->csp[index];

		/* Whether it only reports, and what gave it. */
		disposition = 'e';
		if (policy->report_only)
			disposition = 'r';
		origin = 'h';
		if (policy->from_meta)
			origin = 'm';
		error = wb_buffer_printf(out, "P %c%c ", disposition, origin);
		if (error != 0)
			return error;

		/* The URL that 'self' stands for, then the policy's text. */
		error = csp_carry_text(policy->self, out);
		if (error != 0)
			return error;
		error = wb_buffer_append_string(out, "\t");
		if (error != 0)
			return error;
		error = csp_carry_text(policy->source, out);
		if (error != 0)
			return error;
		error = wb_buffer_append_string(out, "\n");
		if (error != 0)
			return error;
	}

	/* Succeeded: the policies are in the text. */
	return 0;
}

/*
 * Puts a window under the policies a navigation carried (the lines bind_csp_carry wrote).
 *
 * Each is read again from its text and keeps the 'self' of the document that gave it.  Returns 0, EINVAL for a text
 * that is not such lines, or ENOMEM.
 */
int
bind_csp_take(
	struct bind_window *to,
	const char *carried)
{
	struct bind_csp_policy *copy;
	const char *line;
	const char *stop;
	const char *self_text;
	const char *tab;
	char *self;
	size_t length;
	size_t self_length;
	int report_only;
	int from_meta;
	int error;

	/* A navigation that carries policies has a line for them at least. */
	if (carried[0] == '\0')
		return EINVAL;

	/* Takes the policy of each line. */
	for (line = carried; *line != '\0'; line = stop + 1) {
		stop = strchr(line, '\n');
		if (stop == NULL)
			return EINVAL;
		if (line[0] != 'P')
			return EINVAL;

		/* "P" alone stands for a document under no policy. */
		length = (size_t)(stop - line);
		if (length == 1U)
			continue;

		/* The two flags stand between spaces. */
		if (length < 5U || line[1] != ' ' || line[4] != ' ')
			return EINVAL;
		if (line[2] != 'r' && line[2] != 'e')
			return EINVAL;
		if (line[3] != 'm' && line[3] != 'h')
			return EINVAL;
		report_only = 0;
		if (line[2] == 'r')
			report_only = 1;
		from_meta = 0;
		if (line[3] == 'm')
			from_meta = 1;

		/* The URL that 'self' stands for ends at the tab. */
		self_text = line + 5;
		tab = memchr(self_text, '\t', (size_t)(stop - self_text));
		if (tab == NULL)
			return EINVAL;
		self = NULL;
		self_length = (size_t)(tab - self_text);
		if (self_length != 0) {
			self = malloc(self_length + 1U);
			if (self == NULL)
				return ENOMEM;
			memcpy(self, self_text, self_length);
			self[self_length] = '\0';
		}

		/* The policy read from its text, which the window then holds. */
		copy = NULL;
		error = csp_parse(NULL, tab + 1, (size_t)(stop - (tab + 1)), report_only, from_meta, self, &copy);
		free(self);
		if (error != 0)
			return error;
		if (copy == NULL)
			continue;
		error = csp_append(&to->csp, &to->csp_count, copy);
		if (error != 0) {
			csp_policy_free(copy);
			return error;
		}
	}

	/* A document under a policy asks it of its style attributes. */
	csp_govern(to);

	/* Succeeded: the window is under the carried policies. */
	return 0;
}

/*
 * Releases the policies of a window.
 */
void
bind_csp_release(
	struct bind_window *window)
{
	size_t index;

	/* Frees each policy and the table. */
	for (index = 0; index < window->csp_count; index++)
		csp_policy_free(window->csp[index]);
	free(window->csp);
	window->csp = NULL;
	window->csp_count = 0;
	window->trusted_required = 0;
}

/*
 * Tells whether a source list covers a URL: some expression of the list does.
 *
 * self is the URL of the document the policy belongs to ('self', and the scheme of an expression that has none).
 * redirected says the URL is where a redirect ended: the path of an expression is then not compared.
 */
int
bind_csp_list_matches(
	const char *list,
	size_t length,
	const struct net_url *url,
	const struct net_url *self,
	int redirected)
{
	const char *cursor;
	const char *end;
	const char *token;
	size_t token_length;
	int matched;

	/* Goes token by token, the white space between them aside. */
	cursor = list;
	end = list + length;
	while (csp_next_token(&cursor, end, &token, &token_length)) {
		/* A quoted keyword other than 'self' covers nothing, 'none' included. */
		matched = csp_expression_matches(token, token_length, url, self, redirected);
		if (matched)
			return 1;
	}

	/* Failed: no expression covered the URL, or the list was empty. */
	return 0;
}

/*
 * Tells what a picture or other resource of a kind is judged by in a window: the window's number when one of its
 * policies (a reporting one too, which has to tell) has a directive for the kind, 0 when none has or there is no
 * window.  A caller keeps what was judged for one window apart from another's by this.
 */
uint64_t
bind_csp_governs(
	const struct bind_window *window,
	enum bind_csp_kind kind)
{
	size_t index;
	int position;
	int picked;

	/* A window under no policy judges nothing. */
	if (window == NULL || window->csp_count == 0)
		return 0;

	/* The first policy with a directive that answers the kind is enough. */
	for (index = 0; index < window->csp_count; index++) {
		picked = csp_pick(window->csp[index], &csp_kinds[kind], &position);
		if (picked)
			return window->number;
	}

	/* Succeeded: no policy looks at the kind. */
	return 0;
}

/*
 * Writes the URL of a request that a window's document is about to make again as the secure one, when a policy of the
 * window asks for that (upgrade-insecure-requests).  It comes before the policies and the mixed content are asked of
 * the URL.  Returns 0, or ENOMEM.
 */
int
bind_csp_upgrade(
	const struct bind_window *window,
	struct wb_buffer *url)
{
	size_t index;

	/* One policy that asks for it is enough. */
	if (window == NULL)
		return 0;
	for (index = 0; index < window->csp_count; index++) {
		if (window->csp[index]->upgrades)
			return csp_upgrade_url(url);
	}

	/* Succeeded: no policy changes the URL. */
	return 0;
}

/* Writes a URL again as bind_csp_upgrade does, by the policies read ahead of a document (NULL: none). */
int
bind_csp_set_upgrade(
	const struct bind_csp_set *set,
	struct wb_buffer *url)
{
	size_t index;

	/* One policy that asks for it is enough. */
	if (set == NULL)
		return 0;
	for (index = 0; index < set->count; index++) {
		if (set->policies[index]->upgrades)
			return csp_upgrade_url(url);
	}

	/* Succeeded: no policy changes the URL. */
	return 0;
}

/*
 * Appends to a text the rules that a window's enforced policies give for a redirect of an action of a kind.
 *
 * A line "S <URL>" says what 'self' stands for in the "E <source list>" lines after it.  A policy that only reports
 * stops nothing and gives no line.  Returns 0, or ENOMEM.
 */
int
bind_csp_hop_rules(
	const struct bind_window *window,
	enum bind_csp_kind kind,
	struct wb_buffer *out)
{
	const struct bind_csp_policy *policy;
	const struct csp_entry *entry;
	size_t index;
	int position;
	int picked;
	int error;

	/* Writes the lines of each enforced policy that governs the kind of action. */
	for (index = 0; index < window->csp_count; index++) {
		policy = window->csp[index];
		if (policy->report_only)
			continue;
		picked = csp_pick(policy, &csp_kinds[kind], &position);
		if (!picked)
			continue;
		entry = &policy->entries[csp_kinds[kind].chain[position]];

		/* What 'strict-dynamic' trusts is not looked at by its host. */
		if (kind == BIND_CSP_WORKER && (entry->flags & CSP_STRICT_DYNAMIC) != 0U)
			continue;
		error = csp_hop_lines(policy, entry, out);
		if (error != 0)
			return error;
	}

	/* Succeeded: the policies' rules are in the text. */
	return 0;
}

/*
 * Reads an element's current nonce (from its JS nonce property slot if set,
 * else its nonce content attribute) into out as UTF-8.  Returns 0, or ENOMEM.
 */
int
bind_csp_element_nonce(
	struct bind_window *window,
	struct dom_element *element,
	struct wb_buffer *out)
{
	struct bind_csp_request request;
	struct csp_check check;
	int error;

	/* Without a live window or element, the nonce is empty. */
	if (window == NULL || window->detached || element == NULL)
		return 0;

	/* Reads the nonce through the standard element-nonce path once. */
	memset(&request, 0, sizeof(request));
	request.element = element;
	csp_check_open(&check, window, &request);
	error = csp_element_nonce(&check);
	if (error == 0 && check.nonce.length != 0U)
		error = wb_buffer_append(out, check.nonce.data, check.nonce.length);
	csp_check_close(&check);
	if (error != 0)
		return error;

	/* Succeeded: out holds the element's nonce (empty when absent). */
	return 0;
}

/*
 * Appends to a text the rules that the redirects of an element's resource of
 * kind_id are asked of, using a pre-read nonce snapshot when has_nonce is set.
 *
 * A policy that only reports stops nothing; one that lets the resource in by
 * its nonce, or (for scripts) trusts what 'strict-dynamic' trusts, does not
 * look at hosts and gives no line.  Nothing is added when no policy looks at
 * the URL.  Returns 0, or ENOMEM.
 */
int
bind_csp_element_rules_nonce(
	struct bind_window *window,
	enum bind_csp_kind kind_id,
	int has_nonce,
	const char *nonce,
	struct wb_buffer *out)
{
	struct bind_csp_request request;
	struct csp_check check;
	const struct bind_csp_policy *policy;
	const struct csp_entry *entry;
	const char *list;
	size_t length;
	size_t index;
	int matches;
	int position;
	int picked;
	int takes_nonce;
	int error;

	/* A window under no policy asks nothing of a redirect. */
	if (window == NULL || window->csp_count == 0)
		return 0;

	/* Only script and style elements can be exempted by a nonce. */
	takes_nonce = 0;
	if (kind_id == BIND_CSP_SCRIPT_ELEM || kind_id == BIND_CSP_STYLE_ELEM)
		takes_nonce = 1;

	/* Uses the caller's nonce snapshot without entering JS again. */
	memset(&request, 0, sizeof(request));
	request.kind = kind_id;
	request.has_nonce = has_nonce;
	request.nonce = nonce;
	csp_check_open(&check, window, &request);
	error = 0;

	/* Each enforced policy whose source list looks at the resource's URL. */
	for (index = 0; index < window->csp_count && error == 0; index++) {
		policy = window->csp[index];
		if (policy->report_only)
			continue;
		picked = csp_pick(policy, &csp_kinds[kind_id], &position);
		if (!picked)
			continue;
		entry = &policy->entries[csp_kinds[kind_id].chain[position]];
		if (kind_id == BIND_CSP_SCRIPT_ELEM && (entry->flags & CSP_STRICT_DYNAMIC) != 0U)
			continue;
		if (takes_nonce && (entry->flags & CSP_HAS_NONCE) != 0U) {
			list = csp_list(entry, &length);
			error = csp_nonce_matches(&check, list, length, &matches);
			if (error != 0 || matches)
				continue;
		}
		error = csp_hop_lines(policy, entry, out);
	}
	csp_check_close(&check);
	if (error != 0)
		return error;

	/* Succeeded: the rules are in the text. */
	return 0;
}

/*
 * Appends to a text the rules that the redirects of an element's resource of
 * kind_id are asked of.
 *
 * element is the requesting element (NULL: an import, which no nonce lets in).
 * A policy that only reports stops nothing; one that lets the resource in by
 * its nonce, or (for scripts) trusts what 'strict-dynamic' trusts, does not
 * look at hosts and gives no line.  Nothing is added when no policy looks at
 * the URL.  Returns 0, or ENOMEM.
 */
int
bind_csp_element_rules(
	struct bind_window *window,
	enum bind_csp_kind kind_id,
	struct dom_element *element,
	struct wb_buffer *out)
{
	struct bind_csp_request request;
	struct csp_check check;
	const struct bind_csp_policy *policy;
	const struct csp_entry *entry;
	const char *list;
	size_t length;
	size_t index;
	int matches;
	int position;
	int picked;
	int takes_nonce;
	int error;

	/* A window under no policy asks nothing of a redirect. */
	if (window == NULL || window->csp_count == 0)
		return 0;

	/* Only script and style elements can be exempted by a nonce. */
	takes_nonce = 0;
	if (kind_id == BIND_CSP_SCRIPT_ELEM || kind_id == BIND_CSP_STYLE_ELEM)
		takes_nonce = 1;

	/* The element's nonce is read through a request of its own. */
	memset(&request, 0, sizeof(request));
	request.kind = kind_id;
	request.element = element;
	csp_check_open(&check, window, &request);
	error = 0;

	/* Each enforced policy whose source list looks at the resource's URL. */
	for (index = 0; index < window->csp_count && error == 0; index++) {
		policy = window->csp[index];
		if (policy->report_only)
			continue;
		picked = csp_pick(policy, &csp_kinds[kind_id], &position);
		if (!picked)
			continue;
		entry = &policy->entries[csp_kinds[kind_id].chain[position]];
		if (kind_id == BIND_CSP_SCRIPT_ELEM && (entry->flags & CSP_STRICT_DYNAMIC) != 0U)
			continue;
		if (takes_nonce && (entry->flags & CSP_HAS_NONCE) != 0U) {
			list = csp_list(entry, &length);
			error = csp_nonce_matches(&check, list, length, &matches);
			if (error != 0 || matches)
				continue;
		}
		error = csp_hop_lines(policy, entry, out);
	}
	csp_check_close(&check);
	if (error != 0)
		return error;

	/* Succeeded: the rules are in the text. */
	return 0;
}

/*
 * Appends to a text the rules that the redirects of a script a window asks for are asked of.
 */
int
bind_csp_script_rules(
	struct bind_window *window,
	struct dom_element *element,
	struct wb_buffer *out)
{
	int error;

	/* Delegates to the element redirect rules helper for script elements. */
	error = bind_csp_element_rules(window, BIND_CSP_SCRIPT_ELEM, element, out);
	if (error != 0)
		return error;

	/* Succeeded: the rules are in the text. */
	return 0;
}

/*
 * Judges the URL the redirects of a script reached, or were refused at, by the rules bind_csp_script_rules wrote.
 *
 * asked is the URL the script was asked for and reached the one the redirects came to.  *refused is 1 when the rules
 * do not let the script be of that URL; each policy it breaks (only the reporting ones when it is not refused) tells
 * of it, its event naming the URL asked for.  Nothing is judged when there was no redirect.  Returns 0, or ENOMEM.
 */
int
bind_csp_script_redirected(
	struct bind_window *window,
	struct dom_element *element,
	const char *rules,
	const char *asked,
	const char *reached,
	int *refused)
{
	struct bind_csp_request request;
	struct csp_check check;
	const struct bind_csp_policy *policy;
	const struct csp_kind *kind;
	size_t index;
	int position;
	int permitted;
	int picked;
	int differs;
	int error;

	/* Only a window under a policy judges, and only a URL other than the one asked for. */
	*refused = 0;
	if (window == NULL || window->detached || window->csp_count == 0)
		return 0;
	if (reached == NULL || reached[0] == '\0')
		return 0;
	differs = strcmp(asked, reached);
	if (differs == 0)
		return 0;

	/* The URL reached is the request's, and the URL asked for is what an event shows. */
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_SCRIPT_ELEM;
	request.url = reached;
	request.asked = asked;
	request.redirected = 1;
	request.element = element;
	csp_check_open(&check, window, &request);
	error = csp_request_url(&check);

	/* The rules refuse the URL as the network thread does; one that cannot be read is covered by none. */
	if (error == 0) {
		if (!check.url_valid)
			*refused = 1;
		else
			*refused = bind_csp_hop_refused(rules != NULL ? rules : "", &check.url);
	}

	/* Tells of the policies the URL breaks; one that enforces stopped a refused script, and one that reports never does. */
	kind = &csp_kinds[BIND_CSP_SCRIPT_ELEM];
	for (index = 0; index < window->csp_count && error == 0; index++) {
		policy = window->csp[index];
		if (!*refused && !policy->report_only)
			continue;
		picked = csp_pick(policy, kind, &position);
		if (!picked)
			continue;
		error = csp_policy_decide(&check, policy, &policy->entries[kind->chain[position]], &permitted);
		if (error == 0 && !permitted)
			error = csp_report(&check, policy, kind, position);
	}
	csp_check_close(&check);
	if (error != 0)
		return error;

	/* Succeeded: refused says what the rules decided. */
	return 0;
}

/*
 * Tells whether rules refuse the next URL of a redirect.
 *
 * "H" refuses a page sent in the clear (of another machine) to a request made under https; "E" refuses a URL its
 * source list does not cover, with the 'self' of the "S" line before it.  Other lines are not read.  A 'self' that
 * cannot be read refuses the URL.  Reads only its arguments.
 */
int
bind_csp_hop_refused(
	const char *rules,
	const struct net_url *next)
{
	struct net_url self;
	const char *line;
	const char *stop;
	const char *self_text;
	size_t self_length;
	size_t length;
	int guarded;
	int matched;
	int plain;
	int error;

	/* Goes through the rules line by line. */
	self_text = NULL;
	self_length = 0;
	for (line = rules; *line != '\0'; line = stop + 1) {
		stop = strchr(line, '\n');
		if (stop == NULL)
			stop = line + strlen(line);
		length = (size_t)(stop - line);

		/* A page in the clear that is not of the machine itself is not reached from https. */
		if (length == 1U && line[0] == 'H') {
			plain = strcmp(next->scheme, "http");
			if (plain == 0) {
				guarded = webauthn_secure_context(next->scheme, next->host != NULL ? next->host : "");
				if (!guarded)
					return 1;
			}
		} else if (length >= 2U && line[0] == 'S' && line[1] == ' ') {
			/* The 'self' of the lists that follow. */
			self_text = line + 2;
			self_length = length - 2U;
		} else if (length >= 2U && line[0] == 'E' && line[1] == ' ') {
			/* A list whose 'self' cannot be read refuses the URL. */
			if (self_text == NULL)
				return 1;
			memset(&self, 0, sizeof(self));
			error = net_url_parse(self_text, self_length, NULL, &self);
			if (error != 0) {
				net_url_release(&self);
				return 1;
			}

			/* The list covers the URL, or the hop is refused. */
			matched = bind_csp_list_matches(line + 2, length - 2U, next, &self, 1);
			net_url_release(&self);
			if (!matched)
				return 1;
		}

		/* The last line has no line break after it. */
		if (*stop == '\0')
			break;
	}

	/* Succeeded: no rule refused the URL. */
	return 0;
}

/*
 * Appends to a text the rules that a window's form-action policies give for the redirects of a form sent to a URL.
 *
 * A line "W <window> <policies>" names the sending window and how many policies it had at the send, a line "U <URL>"
 * the URL the form was sent to as a violation shows it; then come the hop rules of the policies that enforce.  Nothing
 * is added when no policy of the window, a reporting one included, has a form-action.  Returns 0, or ENOMEM.
 */
int
bind_csp_form_rules(
	const struct bind_window *window,
	const char *url,
	struct wb_buffer *out)
{
	struct bind_csp_request request;
	struct csp_check check;
	size_t index;
	int position;
	int picked;
	int governed;
	int error;

	/* Finds whether any policy governs where the window's forms go. */
	governed = 0;
	for (index = 0; index < window->csp_count; index++) {
		picked = csp_pick(window->csp[index], &csp_kinds[BIND_CSP_FORM], &position);
		if (picked)
			governed = 1;
	}
	if (!governed)
		return 0;

	/* The window and its policies at the send, then the URL it was sent to. */
	error = wb_buffer_printf(out, "W %lu %lu\nU ", (unsigned long)window->number, (unsigned long)window->csp_count);
	if (error != 0)
		return error;
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_FORM;
	request.url = url;
	csp_check_open(&check, NULL, &request);
	error = csp_report_uri(&check, out);
	csp_check_close(&check);
	if (error != 0)
		return error;
	error = wb_buffer_append_string(out, "\n");
	if (error != 0)
		return error;

	/* What each hop is asked of. */
	error = bind_csp_hop_rules(window, BIND_CSP_FORM, out);
	if (error != 0)
		return error;

	/* Succeeded: the rules are in the text. */
	return 0;
}

/*
 * Writes the console's line of a form's redirect to a URL that was not followed, for a document whose window that
 * sent the form cannot be told.  Returns 0, or an error number.
 */
int
bind_csp_form_refused_line(
	const char *url,
	struct wb_buffer *out)
{
	struct wb_buffer origin;
	struct net_url parsed;
	int error;

	/* The origin that was refused. */
	wb_buffer_init(&origin);
	memset(&parsed, 0, sizeof(parsed));
	error = net_url_parse(url, strlen(url), NULL, &parsed);
	if (error == 0)
		error = net_url_component(&parsed, NET_URL_ORIGIN, &origin);
	net_url_release(&parsed);
	if (error == 0)
		error = wb_buffer_printf(out, "Refused to follow the redirect of a form to '%s': the form-action policy of the document that sent it does not allow it.", wb_buffer_string(&origin));
	wb_buffer_release(&origin);
	if (error != 0)
		return error;

	/* Succeeded: the line is written. */
	return 0;
}

/*
 * Tells the window that sent a form of a URL its redirects reached that its form-action policies do not allow.
 *
 * rules are those bind_csp_form_rules wrote (with other lines, perhaps), windows the head of the page's list of
 * windows.  *told is 1 when the window that sent the form is among them; nothing is told of the URL the form was sent
 * to, which the send's own check told of.  The violation is told of the URL the form was sent to.  Returns 0, or
 * ENOMEM.
 */
int
bind_csp_form_redirected(
	struct bind_window *windows,
	const char *rules,
	const char *url,
	int *told)
{
	struct bind_csp_request reached;
	struct bind_csp_request sent;
	struct csp_check decide;
	struct csp_check report;
	struct bind_window *window;
	const struct bind_csp_policy *policy;
	struct wb_buffer shown;
	struct wb_buffer action;
	const char *line;
	const char *stop;
	const char *number_text;
	const char *action_text;
	char *after;
	unsigned long number;
	unsigned long count;
	size_t index;
	size_t action_length;
	int position;
	int permitted;
	int picked;
	int differs;
	int error;

	/* The "W" and "U" lines of the rules. */
	*told = 0;
	number_text = NULL;
	action_text = NULL;
	action_length = 0;
	for (line = rules; *line != '\0'; line = stop + 1) {
		stop = strchr(line, '\n');
		if (stop == NULL)
			break;
		if (line[0] == 'W' && line[1] == ' ') {
			number_text = line + 2;
		} else if (line[0] == 'U' && line[1] == ' ') {
			action_text = line + 2;
			action_length = (size_t)(stop - action_text);
		}
	}
	if (number_text == NULL || action_text == NULL)
		return 0;
	number = strtoul(number_text, &after, 10);
	count = strtoul(after, &after, 10);

	/* The window that sent the form, unless it is gone. */
	for (window = windows; window != NULL; window = window->list_next) {
		if (!window->detached && (unsigned long)window->number == number)
			break;
	}
	if (window == NULL)
		return 0;
	*told = 1;
	if (count > window->csp_count)
		count = (unsigned long)window->csp_count;

	/* The URL reached decides; the URL the form was sent to is what a violation tells of. */
	memset(&reached, 0, sizeof(reached));
	reached.kind = BIND_CSP_FORM;
	reached.url = url;
	reached.redirected = 1;
	csp_check_open(&decide, window, &reached);
	wb_buffer_init(&shown);
	wb_buffer_init(&action);
	error = csp_report_uri(&decide, &shown);
	if (error == 0)
		error = wb_buffer_append(&action, action_text, action_length);

	/* A URL no other than the one sent to was told of at the send. */
	differs = 0;
	if (error == 0)
		differs = strcmp(wb_buffer_string(&shown), wb_buffer_string(&action));
	wb_buffer_release(&shown);
	if (error != 0 || differs == 0) {
		wb_buffer_release(&action);
		csp_check_close(&decide);
		return error;
	}
	memset(&sent, 0, sizeof(sent));
	sent.kind = BIND_CSP_FORM;
	sent.url = wb_buffer_string(&action);
	csp_check_open(&report, window, &sent);

	/* Tells of each policy the window had at the send that the URL reached breaks. */
	for (index = 0; index < count && error == 0; index++) {
		policy = window->csp[index];
		picked = csp_pick(policy, &csp_kinds[BIND_CSP_FORM], &position);
		if (!picked)
			continue;
		error = csp_policy_decide(&decide, policy, &policy->entries[csp_kinds[BIND_CSP_FORM].chain[position]], &permitted);
		if (error == 0 && !permitted)
			error = csp_report(&report, policy, &csp_kinds[BIND_CSP_FORM], position);
	}
	csp_check_close(&report);
	csp_check_close(&decide);
	wb_buffer_release(&action);
	if (error != 0)
		return error;

	/* Succeeded: the violations of the redirect are told. */
	return 0;
}

/*
 * Checks a string that is about to be made into code (eval, Function, a timer's string).
 *
 * A policy that does not allow 'unsafe-eval' makes the call throw an EvalError.  Returns 0 to let the string
 * through, VM_THROWN when the error was thrown, or ENOMEM.
 */
int
bind_csp_compile_strings(
	struct vm_realm *realm,
	const struct vm_string *source,
	unsigned how)
{
	struct bind_window *window;
	struct bind_csp_request request;
	struct wb_units units;
	struct wb_buffer directive;
	struct wb_buffer message;
	vm_value kept;
	size_t mark;
	int function;
	int allowed;
	int error;

	/* A realm with no window, or a window under no policy, makes code of any string. */
	window = realm->host;
	if (window == NULL || window->csp_count == 0)
		return 0;

	/* A document that requires trusted values judges the string first. */
	if (window->trusted_required && (how & VM_COMPILE_TRUSTED) == 0U) {
		function = (how & VM_COMPILE_FUNCTION) != 0U;
		mark = vm_pin_enter(realm->heap);
		vm_pin_local(realm->heap, &kept);
		kept = vm_value_cell(source);
		error = bind_trusted_compile(realm, window->document, source, function);
		source = (const struct vm_string *)vm_value_as_cell(kept);
		vm_pin_leave(realm->heap, mark);
		if (error != 0)
			return error;

		/* The default policy's script may have taken the window away. */
		window = realm->host;
		if (window == NULL || window->csp_count == 0)
			return 0;
	}

	/* The source's characters, which the sample and the hashes read. */
	wb_units_init(&units);
	error = vm_string_append_units(source, &units);
	if (error != 0) {
		wb_units_release(&units);
		return error;
	}

	/* Asks the policies. */
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_EVAL;
	request.text = units.data;
	request.text_length = units.length;
	wb_buffer_init(&directive);
	allowed = 1;
	error = bind_csp_check(window, &request, &allowed, &directive);
	wb_units_release(&units);
	if (error != 0) {
		wb_buffer_release(&directive);
		return error;
	}
	if (allowed) {
		wb_buffer_release(&directive);
		return 0;
	}

	/* The script gets the error that says which directive refused. */
	wb_buffer_init(&message);
	error = wb_buffer_append_string(&message, "Evaluating a string as JavaScript violates the following Content Security Policy directive because 'unsafe-eval' is not an allowed source of script: \"");
	if (error == 0)
		error = wb_buffer_append(&message, directive.data, directive.length);
	if (error == 0)
		error = wb_buffer_append_string(&message, "\".");
	wb_buffer_release(&directive);
	if (error != 0) {
		wb_buffer_release(&message);
		return error;
	}
	error = vm_throw_error(realm, VM_ERROR_EVAL, wb_buffer_string(&message));
	wb_buffer_release(&message);

	/* Succeeded in refusing: the error is thrown. */
	return error;
}

/*
 * Checks that bytes may be compiled as a WebAssembly module.
 *
 * A policy that allows neither 'wasm-unsafe-eval' nor 'unsafe-eval' makes the compile throw a CompileError, whose
 * message who heads.  Returns 0 to let the bytes through, VM_THROWN when the error was thrown, or ENOMEM.
 */
int
bind_csp_compile_wasm(
	struct vm_realm *realm,
	const char *who)
{
	struct bind_window *window;
	struct bind_csp_request request;
	struct wb_buffer directive;
	struct wb_buffer message;
	int allowed;
	int error;

	/* A realm with no window, or a window under no policy, compiles any bytes. */
	window = realm->host;
	if (window == NULL || window->csp_count == 0)
		return 0;

	/* Asks the policies. */
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_WASM;
	wb_buffer_init(&directive);
	allowed = 1;
	error = bind_csp_check(window, &request, &allowed, &directive);
	if (error != 0) {
		wb_buffer_release(&directive);
		return error;
	}
	if (allowed) {
		wb_buffer_release(&directive);
		return 0;
	}

	/* The script gets the error that says which directive refused. */
	wb_buffer_init(&message);
	error = wb_buffer_printf(&message, "%s: Compiling or instantiating WebAssembly module violates the following Content Security policy directive because 'unsafe-eval' is not an allowed source of script in the following Content Security Policy directive: \"", who);
	if (error == 0)
		error = wb_buffer_append(&message, directive.data, directive.length);
	if (error == 0)
		error = wb_buffer_append_string(&message, "\".");
	wb_buffer_release(&directive);
	if (error != 0) {
		wb_buffer_release(&message);
		return error;
	}
	error = vm_throw_error(realm, VM_ERROR_WASM_COMPILE, wb_buffer_string(&message));
	wb_buffer_release(&message);

	/* Succeeded in refusing: the error is thrown. */
	return error;
}

/* Prepares the state of a check of one request against a window's policies. */
static void
csp_check_open(
	struct csp_check *check,
	struct bind_window *window,
	const struct bind_csp_request *request)
{
	/* Nothing is parsed or made until a policy needs it. */
	memset(check, 0, sizeof(*check));
	check->window = window;
	check->request = request;
	wb_buffer_init(&check->nonce);
	wb_buffer_init(&check->utf8);
}

/* Releases what a check made. */
static void
csp_check_close(
	struct csp_check *check)
{
	/* The URL parsed and the texts made. */
	if (check->url_parsed)
		net_url_release(&check->url);
	wb_buffer_release(&check->nonce);
	wb_buffer_release(&check->utf8);
}

/* Gives the ASCII lowercase of a byte. */
static int
csp_lower(
	int c)
{
	if (c >= 'A' && c <= 'Z')
		return c + ('a' - 'A');
	return c;
}

/* Tells whether a byte is the ASCII white space of a policy. */
static int
csp_is_space(
	int c)
{
	if (c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r')
		return 1;
	return 0;
}

/* Tells whether a text equals a lowercase literal, whatever its case. */
static int
csp_equal(
	const char *text,
	size_t length,
	const char *literal)
{
	size_t index;

	/* The lengths must agree before a byte is compared. */
	if (strlen(literal) != length)
		return 0;
	for (index = 0; index < length; index++) {
		if (csp_lower((unsigned char)text[index]) != (unsigned char)literal[index])
			return 0;
	}

	/* Succeeded: every byte agreed. */
	return 1;
}

/* Tells whether two texts are equal, whatever their case. */
static int
csp_equal_text(
	const char *left,
	size_t left_length,
	const char *right,
	size_t right_length)
{
	size_t index;

	/* The lengths must agree before a byte is compared. */
	if (left_length != right_length)
		return 0;
	for (index = 0; index < left_length; index++) {
		if (csp_lower((unsigned char)left[index]) != csp_lower((unsigned char)right[index]))
			return 0;
	}

	/* Succeeded: every byte agreed. */
	return 1;
}

/* Tells whether a text starts with a lowercase literal, whatever its case. */
static int
csp_prefix(
	const char *text,
	size_t length,
	const char *prefix)
{
	size_t prefix_length;

	/* The text must be at least as long as the prefix. */
	prefix_length = strlen(prefix);
	if (length < prefix_length)
		return 0;

	/* Succeeded or failed: the first bytes are compared. */
	return csp_equal(text, prefix_length, prefix);
}

/* Narrows a text to what is between its white space. */
static void
csp_trim(
	const char **start,
	const char **end)
{
	/* The white space at the front. */
	while (*start < *end && csp_is_space((unsigned char)**start))
		(*start)++;

	/* The white space at the back. */
	while (*end > *start && csp_is_space((unsigned char)(*end)[-1]))
		(*end)--;
}

/* Tells whether a text is a scheme: a letter, then letters, digits, "+", "-" or ".". */
static int
csp_scheme_valid(
	const char *text,
	size_t length)
{
	size_t index;
	int c;

	/* A scheme starts with a letter. */
	if (length == 0)
		return 0;
	c = csp_lower((unsigned char)text[0]);
	if (c < 'a' || c > 'z')
		return 0;

	/* The rest has the characters a scheme may have. */
	for (index = 1; index < length; index++) {
		c = csp_lower((unsigned char)text[index]);
		if (c >= 'a' && c <= 'z')
			continue;
		if (c >= '0' && c <= '9')
			continue;
		if (c == '+' || c == '-' || c == '.')
			continue;
		return 0;
	}

	/* Succeeded: the text is a scheme. */
	return 1;
}

/* Tells whether a scheme in a source expression covers a URL's scheme (http covers https, ws covers wss, http and https, wss covers https). */
static int
csp_scheme_match(
	const char *wanted,
	size_t wanted_length,
	const char *scheme)
{
	size_t length;

	/* The same scheme. */
	length = strlen(scheme);
	if (csp_equal_text(wanted, wanted_length, scheme, length))
		return 1;

	/* A secure scheme answers the plain one it upgrades. */
	if (csp_equal(wanted, wanted_length, "http") && csp_equal(scheme, length, "https"))
		return 1;
	if (csp_equal(wanted, wanted_length, "ws")) {
		if (csp_equal(scheme, length, "wss"))
			return 1;
		if (csp_equal(scheme, length, "http"))
			return 1;
		if (csp_equal(scheme, length, "https"))
			return 1;
	}
	if (csp_equal(wanted, wanted_length, "wss") && csp_equal(scheme, length, "https"))
		return 1;

	/* Failed: the scheme is not covered. */
	return 0;
}

/* Gives a URL's port, its scheme's default one for a URL that has none. */
static int
csp_effective_port(
	const struct net_url *url)
{
	if (url->port != -1)
		return url->port;
	return net_url_default_port(url->scheme);
}

/* Tells whether a host matches a host expression: exactly, or by the suffix after a leading "*". */
static int
csp_host_matches(
	const char *pattern,
	size_t pattern_length,
	const char *host)
{
	size_t host_length;

	/* A URL with no host matches no host expression. */
	if (host == NULL)
		return 0;
	host_length = strlen(host);

	/* A leading "*" stands for any prefix, before a dot. */
	if (pattern_length != 0 && pattern[0] == '*') {
		pattern++;
		pattern_length--;
		if (pattern_length != 0 && pattern[0] != '.')
			return 0;
		if (host_length < pattern_length)
			return 0;
		return csp_equal_text(host + (host_length - pattern_length), pattern_length, pattern, pattern_length);
	}

	/* Otherwise the whole host is equal. */
	return csp_equal_text(host, host_length, pattern, pattern_length);
}

/* Tells whether the port part of a host expression ("*", or digits; NULL when none) covers a URL's port. */
static int
csp_port_matches(
	const char *port,
	size_t port_length,
	const struct net_url *url)
{
	long number;
	size_t index;

	/* No port in the expression means the URL has none either. */
	if (port == NULL)
		return url->port == -1;

	/* "*" is any port. */
	if (port_length == 1U && port[0] == '*')
		return 1;

	/* Digits only, and a port a URL can have. */
	if (port_length == 0)
		return 0;
	number = 0;
	for (index = 0; index < port_length; index++) {
		if (port[index] < '0' || port[index] > '9')
			return 0;
		number = number * 10L + (long)(port[index] - '0');
		if (number > CSP_PORT_MAX)
			return 0;
	}

	/* The URL's port, or its scheme's default when it has none. */
	if (url->port == -1)
		return number == (long)net_url_default_port(url->scheme);
	return number == (long)url->port;
}

/*
 * Tells whether the path of a host expression covers a URL's path.
 *
 * An expression path that ends with a slash covers every path that starts with it; any other must equal the URL's
 * path.  A URL a redirect ended at is not compared by path, as the redirect would show the path to the page.
 */
static int
csp_path_matches(
	const char *expression,
	size_t length,
	const struct net_url *url,
	int redirected)
{
	const char *path;
	size_t path_length;

	/* An expression with no path covers every path, and so does a redirect's end. */
	if (length == 0 || redirected)
		return 1;
	path = url->path;
	if (path == NULL)
		path = "/";
	path_length = strlen(path);

	/* A slash at the end makes a directory: the path starts with it. */
	if (expression[length - 1U] == '/') {
		if (path_length < length)
			return 0;
		return memcmp(path, expression, length) == 0;
	}

	/* Otherwise the whole path is equal. */
	if (path_length != length)
		return 0;
	return memcmp(path, expression, length) == 0;
}

/* Tells whether a host-source expression ([scheme "://"] host [":" port] [path]) covers a URL. */
static int
csp_host_source_matches(
	const char *expression,
	size_t length,
	const struct net_url *url,
	const struct net_url *self,
	int redirected)
{
	const char *end;
	const char *cursor;
	const char *separator;
	const char *scheme;
	const char *host;
	const char *host_end;
	const char *port;
	const char *port_end;
	size_t scheme_length;
	int matched;

	/* The scheme, if the expression names one. */
	end = expression + length;
	cursor = expression;
	scheme = NULL;
	scheme_length = 0;
	separator = wb_memmem(expression, length, "://", 3U);
	if (separator != NULL) {
		scheme = expression;
		scheme_length = (size_t)(separator - expression);
		if (!csp_scheme_valid(scheme, scheme_length))
			return 0;
		cursor = separator + 3;
	}

	/* The host runs to a colon, a slash or the end. */
	host = cursor;
	host_end = cursor;
	while (host_end < end && *host_end != ':' && *host_end != '/')
		host_end++;
	if (host_end == host)
		return 0;
	cursor = host_end;

	/* The port, after a colon, runs to a slash or the end. */
	port = NULL;
	port_end = NULL;
	if (cursor < end && *cursor == ':') {
		cursor++;
		port = cursor;
		while (cursor < end && *cursor != '/')
			cursor++;
		port_end = cursor;
		if (port_end == port)
			return 0;
	}

	/* The path, if any, starts at the slash that is left. */
	matched = csp_path_matches(cursor, (size_t)(end - cursor), url, redirected);
	if (!matched)
		return 0;

	/* The scheme must cover the URL's (the response's own scheme, if the expression names none). */
	if (scheme == NULL) {
		if (!csp_scheme_match(self->scheme, strlen(self->scheme), url->scheme))
			return 0;
	} else {
		if (!csp_scheme_match(scheme, scheme_length, url->scheme))
			return 0;
	}

	/* The host, then the port. */
	if (!csp_host_matches(host, (size_t)(host_end - host), url->host))
		return 0;
	if (port == NULL)
		return csp_port_matches(NULL, 0, url);
	return csp_port_matches(port, (size_t)(port_end - port), url);
}

/* Tells whether "'self'" covers a URL: the response's own origin, or the same host and port reached by a secure scheme. */
static int
csp_self_matches(
	const struct net_url *url,
	const struct net_url *self)
{
	size_t scheme_length;
	size_t host_length;

	/* A URL of no host is not of the response's origin. */
	if (url->host == NULL || self->host == NULL)
		return 0;
	scheme_length = strlen(self->scheme);
	host_length = strlen(self->host);

	/* The host and the port must be those of the response in both cases. */
	if (!csp_equal_text(url->host, strlen(url->host), self->host, host_length))
		return 0;
	if (csp_effective_port(url) != csp_effective_port(self))
		return 0;

	/* The same scheme makes the same origin. */
	if (csp_equal_text(url->scheme, strlen(url->scheme), self->scheme, scheme_length))
		return 1;

	/* A secure scheme, or a plain one reached from a plain one, is as good. */
	if (csp_equal(url->scheme, strlen(url->scheme), "https"))
		return 1;
	if (csp_equal(url->scheme, strlen(url->scheme), "wss"))
		return 1;
	if (csp_equal(self->scheme, scheme_length, "http")) {
		if (csp_equal(url->scheme, strlen(url->scheme), "http"))
			return 1;
		if (csp_equal(url->scheme, strlen(url->scheme), "ws"))
			return 1;
	}

	/* Failed: the scheme is not one that "'self'" lets in. */
	return 0;
}

/* Tells whether one source expression covers a URL; self is the response's own URL. */
static int
csp_expression_matches(
	const char *expression,
	size_t length,
	const struct net_url *url,
	const struct net_url *self,
	int redirected)
{
	/* "*" is any network scheme, and the response's own one. */
	if (length == 1U && expression[0] == '*') {
		if (csp_equal(url->scheme, strlen(url->scheme), "http"))
			return 1;
		if (csp_equal(url->scheme, strlen(url->scheme), "https"))
			return 1;
		return csp_equal_text(url->scheme, strlen(url->scheme), self->scheme, strlen(self->scheme));
	}

	/* A quoted keyword: only "'self'" can cover a URL (a nonce, a hash or an "unsafe" keyword cannot). */
	if (expression[0] == '\'') {
		if (csp_equal(expression, length, "'self'"))
			return csp_self_matches(url, self);
		return 0;
	}

	/* A scheme alone ends with a colon. */
	if (expression[length - 1U] == ':') {
		if (!csp_scheme_valid(expression, length - 1U))
			return 0;
		return csp_scheme_match(expression, length - 1U, url->scheme);
	}

	/* Anything else is a host expression. */
	return csp_host_source_matches(expression, length, url, self, redirected);
}

/* Reads the next white-space-separated token of a source list (0 at the end). */
static int
csp_next_token(
	const char **cursor,
	const char *end,
	const char **token,
	size_t *token_length)
{
	/* The white space before the token. */
	while (*cursor < end && csp_is_space((unsigned char)**cursor))
		(*cursor)++;
	if (*cursor >= end)
		return 0;

	/* The token runs to the next white space. */
	*token = *cursor;
	while (*cursor < end && !csp_is_space((unsigned char)**cursor))
		(*cursor)++;
	*token_length = (size_t)(*cursor - *token);

	/* Succeeded: a token was read. */
	return 1;
}

/* Reads the keywords, nonces and hashes a source list holds into flags. */
static unsigned
csp_scan_flags(
	const char *list,
	size_t length)
{
	const char *cursor;
	const char *end;
	const char *token;
	const char *inner;
	size_t token_length;
	size_t inner_length;
	unsigned flags;
	int differs;

	/* Goes token by token. */
	flags = 0;
	cursor = list;
	end = list + length;
	while (csp_next_token(&cursor, end, &token, &token_length)) {
		/* A keyword, a nonce or a hash is quoted. */
		if (token_length < 3U || token[0] != '\'' || token[token_length - 1U] != '\'')
			continue;
		inner = token + 1;
		inner_length = token_length - 2U;

		/* 'script', the one keyword of require-trusted-types-for, is matched as written. */
		differs = 1;
		if (inner_length == 6U)
			differs = memcmp(inner, "script", 6U);

		/* The other keywords are matched in any case; the nonce and hash sources by their prefix. */
		if (csp_equal(inner, inner_length, "unsafe-inline"))
			flags |= CSP_UNSAFE_INLINE;
		else if (csp_equal(inner, inner_length, "unsafe-eval"))
			flags |= CSP_UNSAFE_EVAL;
		else if (csp_equal(inner, inner_length, "wasm-unsafe-eval"))
			flags |= CSP_WASM_UNSAFE_EVAL;
		else if (csp_equal(inner, inner_length, "unsafe-hashes"))
			flags |= CSP_UNSAFE_HASHES;
		else if (csp_equal(inner, inner_length, "strict-dynamic"))
			flags |= CSP_STRICT_DYNAMIC;
		else if (csp_equal(inner, inner_length, "report-sample"))
			flags |= CSP_REPORT_SAMPLE;
		else if (csp_prefix(inner, inner_length, "nonce-") && inner_length > 6U)
			flags |= CSP_HAS_NONCE;
		else if (csp_prefix(inner, inner_length, "sha256-") || csp_prefix(inner, inner_length, "sha384-") || csp_prefix(inner, inner_length, "sha512-"))
			flags |= CSP_HAS_HASH;
		else if (!differs)
			flags |= CSP_FOR_SCRIPT;
	}

	/* Succeeded: the flags of the list. */
	return flags;
}

/*
 * Finds the directive a name stands for.
 *
 * Gives its index in enum csp_directive; -2 for a directive that is known and needs nothing here; -1 for a name that
 * is not a directive (the policy has a mistake).
 */
static int
csp_directive_index(
	const char *name,
	size_t length)
{
	int index;

	/* The directives a check uses. */
	for (index = 0; index < CSP_COUNT; index++) {
		if (csp_equal(name, length, csp_names[index]))
			return index;
	}

	/* The directives that are known and ignored. */
	for (index = 0; csp_ignored[index] != NULL; index++) {
		if (csp_equal(name, length, csp_ignored[index]))
			return -2;
	}

	/* Failed: not a directive of the policies' syntax. */
	return -1;
}

/* Gives the name of the directive a meta element's policy may not have that a name is (NULL when it is not one). */
static const char *
csp_meta_forbidden(
	const char *name,
	size_t length)
{
	size_t index;

	/* The names a meta element may not carry. */
	for (index = 0; csp_meta_ignored[index] != NULL; index++) {
		if (csp_equal(name, length, csp_meta_ignored[index]))
			return csp_meta_ignored[index];
	}

	/* Failed: the name is allowed. */
	return NULL;
}

/* Frees a policy. */
static void
csp_policy_free(
	struct bind_csp_policy *policy)
{
	int index;

	/* Its text and its directives'. */
	if (policy == NULL)
		return;
	for (index = 0; index < CSP_COUNT; index++)
		free(policy->entries[index].text);
	free(policy->source);
	free(policy->self);
	free(policy);
}

/* Writes a console line made of up to three parts (a part may be NULL). */
static int
csp_console(
	struct bind_window *window,
	int level,
	const char *first,
	const char *second,
	const char *third)
{
	struct wb_buffer line;
	int error;

	/* The line. */
	wb_buffer_init(&line);
	error = wb_buffer_append_string(&line, first);
	if (error == 0 && second != NULL)
		error = wb_buffer_append_string(&line, second);
	if (error == 0 && third != NULL)
		error = wb_buffer_append_string(&line, third);
	if (error != 0) {
		wb_buffer_release(&line);
		return error;
	}

	/* The window's console shows it. */
	bind_console(window, level, wb_buffer_string(&line));
	wb_buffer_release(&line);

	/* Succeeded: the line was written. */
	return 0;
}

/*
 * Reads one policy's text into a table of its directives.
 *
 * window is the console the mistakes of the policy are told to (NULL: none, for a copy of a policy that was told
 * already).  The first of a repeated directive counts.  *out is NULL when no directive of use was found.
 * Returns 0, or ENOMEM.
 */
static int
csp_parse(
	struct bind_window *window,
	const char *text,
	size_t length,
	int report_only,
	int from_meta,
	const char *self,
	struct bind_csp_policy **out)
{
	struct bind_csp_policy *policy;
	const char *cursor;
	const char *end;
	const char *stop;
	const char *start;
	const char *finish;
	const char *name_end;
	const char *forbidden;
	char *name;
	size_t name_length;
	size_t position;
	size_t count;
	int index;
	int error;

	/* The policy's record. */
	*out = NULL;
	policy = calloc(1, sizeof(*policy));
	if (policy == NULL)
		return ENOMEM;
	policy->report_only = report_only;
	policy->from_meta = from_meta;
	policy->source = malloc(length + 1U);
	if (policy->source == NULL) {
		csp_policy_free(policy);
		return ENOMEM;
	}
	memcpy(policy->source, text, length);
	policy->source[length] = '\0';
	if (self != NULL) {
		policy->self = strdup(self);
		if (policy->self == NULL) {
			csp_policy_free(policy);
			return ENOMEM;
		}
	}

	/* Goes through the directives, split by semicolons. */
	count = 0;
	cursor = text;
	end = text + length;
	while (cursor <= end) {
		stop = memchr(cursor, ';', (size_t)(end - cursor));
		if (stop == NULL)
			stop = end;
		start = cursor;
		finish = stop;
		csp_trim(&start, &finish);
		cursor = stop + 1;
		if (finish == start)
			continue;

		/* The name runs to the first white space. */
		name_end = start;
		while (name_end < finish && !csp_is_space((unsigned char)*name_end))
			name_end++;
		name_length = (size_t)(name_end - start);
		index = csp_directive_index(start, name_length);

		/* A name that is not a directive is a mistake of the policy, which the console tells. */
		if (index == -1) {
			name = malloc(name_length + 1U);
			if (name == NULL) {
				csp_policy_free(policy);
				return ENOMEM;
			}
			for (position = 0; position < name_length; position++)
				name[position] = (char)csp_lower((unsigned char)start[position]);
			name[name_length] = '\0';
			if (window != NULL) {
				error = csp_console(window, BIND_CONSOLE_WARN, "Unrecognized Content-Security-Policy directive '", name, "'.");
				if (error != 0) {
					free(name);
					csp_policy_free(policy);
					return error;
				}
			}
			free(name);
			continue;
		}

		/* A directive a meta element may not carry is ignored, as the console tells. */
		if (from_meta) {
			forbidden = csp_meta_forbidden(start, name_length);
			if (forbidden != NULL) {
				if (window != NULL) {
					error = csp_console(window, BIND_CONSOLE_ERROR, "The Content Security Policy directive '", forbidden, "' is ignored when delivered via a <meta> element.");
					if (error != 0) {
						csp_policy_free(policy);
						return error;
					}
				}
				continue;
			}
		}

		/* A directive that is known and has no list is left; the upgrades' marks a policy that enforces. */
		if (index == -2) {
			if (!report_only && csp_equal(start, name_length, "upgrade-insecure-requests"))
				policy->upgrades = 1;
			continue;
		}

		/* Only the first of a repeated directive counts. */
		if (policy->entries[index].text != NULL) {
			if (window != NULL) {
				error = csp_console(window, BIND_CONSOLE_WARN, "Ignoring duplicate Content-Security-Policy directive '", csp_names[index], "'.");
				if (error != 0) {
					csp_policy_free(policy);
					return error;
				}
			}
			continue;
		}

		/* The directive's text and what its list holds. */
		policy->entries[index].text = malloc((size_t)(finish - start) + 1U);
		if (policy->entries[index].text == NULL) {
			csp_policy_free(policy);
			return ENOMEM;
		}
		memcpy(policy->entries[index].text, start, (size_t)(finish - start));
		policy->entries[index].text[finish - start] = '\0';
		policy->entries[index].name_length = name_length;
		policy->entries[index].flags = csp_scan_flags(name_end, (size_t)(finish - name_end));
		count++;
	}

	/* A policy with no directive of use does nothing. */
	if (count == 0 && !policy->upgrades) {
		csp_policy_free(policy);
		return 0;
	}

	/* Succeeded: the policy is read. */
	*out = policy;
	return 0;
}

/* Writes an http or ws URL again as the https or wss one of its host; another URL, and a text that is none, is left. */
static int
csp_upgrade_url(
	struct wb_buffer *url)
{
	struct net_url parsed;
	struct wb_buffer text;
	struct wb_buffer secure;
	size_t scheme;
	int error;

	/* Only a request in the clear has a secure one. */
	if (strncmp(wb_buffer_string(url), "http:", 5) != 0 && strncmp(wb_buffer_string(url), "ws:", 3) != 0)
		return 0;

	/* The URL without the port that its scheme implies, which the secure scheme does not use. */
	wb_buffer_init(&text);
	wb_buffer_init(&secure);
	error = net_url_parse(wb_buffer_string(url), url->length, NULL, &parsed);
	if (error == 0) {
		error = net_url_serialize(&parsed, 0, &text);
		net_url_release(&parsed);
	}

	/* The same with the secure scheme, read again for the port that one implies. */
	if (error == 0) {
		scheme = strcspn(wb_buffer_string(&text), ":");
		error = wb_buffer_printf(&secure, "%.*ss%s", (int)scheme, wb_buffer_string(&text), wb_buffer_string(&text) + scheme);
	}
	if (error == 0)
		error = net_url_parse(wb_buffer_string(&secure), secure.length, NULL, &parsed);
	if (error == 0) {
		wb_buffer_clear(url);
		error = net_url_serialize(&parsed, 0, url);
		net_url_release(&parsed);
	}
	wb_buffer_release(&text);
	wb_buffer_release(&secure);

	/* A text that is no URL stays for its user to refuse. */
	if (error == EINVAL)
		return 0;
	if (error != 0)
		return error;

	/* Succeeded: the request goes over a secure connection. */
	return 0;
}

/* Adds a policy to a table (the table owns it when this succeeds). */
static int
csp_append(
	struct bind_csp_policy ***table,
	size_t *count,
	struct bind_csp_policy *policy)
{
	struct bind_csp_policy **grown;

	/* The table grows by one. */
	grown = realloc(*table, (*count + 1U) * sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;
	*table = grown;
	grown[*count] = policy;
	(*count)++;

	/* Succeeded: the table holds the policy. */
	return 0;
}

/*
 * Makes a window's document record policy governance for its style attributes and style elements, and the window
 * whether its sinks require trusted values.
 */
static void
csp_govern(
	struct bind_window *window)
{
	uint64_t attr_governed;
	uint64_t elem_governed;

	/* The sinks ask one field, not the policies. */
	window->trusted_required = csp_requires_trusted(window);

	/* The document's parsers keep the text of the scripts they leave unstarted, its templates' parsers too. */
	if (window->document != NULL) {
		window->document->script_texts_kept = window->trusted_required;
		dom_document_hooks_follow(window->document);
	}

	/* Checks whether any policy covers style attributes or style elements. */
	attr_governed = bind_csp_governs(window, BIND_CSP_STYLE_ATTR);
	elem_governed = bind_csp_governs(window, BIND_CSP_STYLE_ELEM);
	if (attr_governed == 0U && elem_governed == 0U)
		return;

	/* Installs the attribute hook and element flag, propagating to the template document as well. */
	if (attr_governed != 0U)
		window->document->style_admitted = bind_csp_style_attribute;
	if (elem_governed != 0U)
		window->document->style_elem_governed = 1;
	dom_document_hooks_follow(window->document);
}

/* Tells whether a policy of a window, one that only reports included, requires trusted values at the script sinks. */
static int
csp_requires_trusted(
	const struct bind_window *window)
{
	const struct csp_entry *entry;
	size_t index;

	/* One policy with the directive and its one keyword is enough. */
	for (index = 0; index < window->csp_count; index++) {
		entry = &window->csp[index]->entries[CSP_REQUIRE_TRUSTED];
		if (entry->text != NULL && (entry->flags & CSP_FOR_SCRIPT) != 0U)
			return 1;
	}

	/* Succeeded: none does. */
	return 0;
}

/*
 * Asks the policy about a node and every node after it in its tree and, before what follows an element, about its shadow
 * tree or its template's contents.  The walk comes back up by the trees' hosts, so no nesting of them is too deep for it.
 */
static int
csp_styles_walk(
	struct dom_node *node)
{
	struct dom_node *walk;
	struct dom_node *next;
	struct dom_node *root;
	struct dom_node *top;
	struct dom_node *inner;
	struct dom_element *element;
	struct dom_element *host;
	int error;

	/* Goes through the nodes from the first one asked to the end of the tree. */
	top = dom_tree_root(node);
	root = top;
	walk = node;
	while (walk != NULL) {
		/* Asks about an element, and finds the tree inside it. */
		inner = NULL;
		if (walk->type == DOM_ELEMENT) {
			element = (struct dom_element *)walk;
			error = dom_element_style_made(element);
			if (error != 0)
				return error;
			inner = element->shadow_root;
			if (inner == NULL)
				inner = element->content;
		}

		/* A tree inside an element is not a part of this one: it is walked before what follows the element. */
		if (inner != NULL) {
			root = inner;
			walk = inner;
			continue;
		}

		/* At the end of an inner tree, the walk goes on in its host's contents after its shadow tree, or after its host. */
		next = bind_following(walk, root);
		while (next == NULL && root != top) {
			host = dom_fragment_host(root);
			if (root == host->shadow_root && host->content != NULL) {
				root = host->content;
				next = root;
			} else {
				root = dom_tree_root(&host->node);
				next = bind_following(&host->node, root);
			}
		}
		walk = next;
	}

	/* Succeeded: the trees were asked. */
	return 0;
}

/* Appends a policy's text to a carried line, a line break or tab of it (a meta element's content) made a space. */
static int
csp_carry_text(
	const char *text,
	struct wb_buffer *out)
{
	size_t position;
	char byte;
	int error;

	/* A policy without a 'self' has no text for it. */
	if (text == NULL)
		return 0;

	/* Appends each byte, the line kept one line with one tab. */
	for (position = 0; text[position] != '\0'; position++) {
		byte = text[position];
		if (byte == '\n' || byte == '\r' || byte == '\t')
			byte = ' ';
		error = wb_buffer_append(out, &byte, 1U);
		if (error != 0)
			return error;
	}

	/* Succeeded: the text is in the line. */
	return 0;
}

/* Gives the source list of a directive (the text after its name). */
static const char *
csp_list(
	const struct csp_entry *entry,
	size_t *length)
{
	/* The list is what follows the name. */
	*length = strlen(entry->text) - entry->name_length;
	return entry->text + entry->name_length;
}

/* Appends the lines a policy's source list gives for a redirect: what 'self' stands for, then the list.  Returns 0, or ENOMEM. */
static int
csp_hop_lines(
	const struct bind_csp_policy *policy,
	const struct csp_entry *entry,
	struct wb_buffer *out)
{
	const char *list;
	const char *self;
	size_t length;
	size_t position_in_list;
	int error;
	char byte;

	/* The URL that 'self' stands for, then the start of the list's line. */
	list = csp_list(entry, &length);
	self = policy->self;
	if (self == NULL)
		self = "about:blank";
	error = wb_buffer_printf(out, "S %s\nE ", self);
	if (error != 0)
		return error;

	/* The list stays on one line: a line break or tab of a meta element's content becomes a space. */
	for (position_in_list = 0; position_in_list < length; position_in_list++) {
		byte = list[position_in_list];
		if (csp_is_space((unsigned char)byte))
			byte = ' ';
		error = wb_buffer_append(out, &byte, 1U);
		if (error != 0)
			return error;
	}
	error = wb_buffer_append_string(out, "\n");
	if (error != 0)
		return error;

	/* Succeeded: the lines are in the text. */
	return 0;
}

/* Parses the URL that 'self' stands for (about:blank for a policy that has none or whose URL cannot be read). */
static int
csp_self_url(
	const struct bind_csp_policy *policy,
	struct net_url *self)
{
	int error;

	/* The policy's own URL. */
	memset(self, 0, sizeof(*self));
	if (policy->self != NULL) {
		error = net_url_parse(policy->self, strlen(policy->self), NULL, self);
		if (error == 0)
			return 0;
		net_url_release(self);
		if (error == ENOMEM)
			return ENOMEM;
	}

	/* The fallback, which names no host. */
	memset(self, 0, sizeof(*self));
	error = net_url_parse("about:blank", 11U, NULL, self);
	if (error != 0) {
		net_url_release(self);
		return error;
	}

	/* Succeeded: self is a URL. */
	return 0;
}

/* Parses the request's URL once; url_valid tells whether it could be read. */
static int
csp_request_url(
	struct csp_check *check)
{
	int error;

	/* Once is enough. */
	if (check->url_parsed)
		return 0;
	check->url_parsed = 1;
	check->url_valid = 0;
	memset(&check->url, 0, sizeof(check->url));
	if (check->request->url == NULL)
		return 0;

	/* A URL that cannot be read is covered by no expression. */
	error = net_url_parse(check->request->url, strlen(check->request->url), NULL, &check->url);
	if (error == ENOMEM)
		return ENOMEM;
	if (error == 0)
		check->url_valid = 1;

	/* Succeeded: the URL, if it is one, is ready. */
	return 0;
}

/*
 * Reads the nonce the page's script gave the element through its nonce property, which the prelude keeps in a slot of its
 * own; *found tells whether the slot held one (it holds none once the nonce attribute changed).
 */
static int
csp_slot_nonce(
	struct csp_check *check,
	int *found)
{
	struct bind_window *window;
	struct vm_realm *realm;
	struct vm_cell *root;
	struct vm_string *string;
	vm_value argument;
	vm_value returned;
	size_t mark;
	int status;

	/* Without the prelude's reader there is no slot. */
	*found = 0;
	window = check->window;
	if (window->nonce_reader == NULL || window->realm == NULL)
		return 0;
	realm = window->realm;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &argument);
	vm_pin_local(realm->heap, &returned);

	/* The element stays alive through the wrapping and the call (no stack is scanned). */
	root = &check->request->element->node.cell;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = bind_wrap(window, &check->request->element->node, &argument);
	returned = VM_VALUE_NULL;
	if (status == 0)
		status = vm_call(realm, vm_value_cell(window->nonce_reader), VM_VALUE_UNDEFINED, &argument, 1, &returned);

	/* A reader that throws has no slot to give. */
	if (status == VM_THROWN) {
		realm->exception = VM_VALUE_UNDEFINED;
		status = 0;
		returned = VM_VALUE_NULL;
	}
	if (status == 0 && vm_value_is_string(returned)) {
		status = vm_to_string(realm, returned, &string);
		if (status == 0)
			status = vm_string_to_utf8(string, &check->nonce);
		if (status == 0)
			*found = 1;
	}
	vm_heap_remove_root(realm->heap, &root);

	/* Succeeded, or memory ran out. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Reads the nonce of the element that asks, once: the slot the nonce property writes, else the nonce attribute. */
static int
csp_element_nonce(
	struct csp_check *check)
{
	struct vm_string *attribute;
	int found;
	int error;

	/* Once is enough. */
	if (check->nonce_read)
		return 0;
	check->nonce_read = 1;

	/* Uses a pre-read nonce snapshot without querying the element's live nonce slot or attribute. */
	if (check->request->has_nonce) {
		if (check->request->nonce != NULL && check->request->nonce[0] != '\0') {
			error = wb_buffer_append_string(&check->nonce, check->request->nonce);
			if (error != 0)
				return error;
		}
		return 0;
	}
	if (check->request->element == NULL)
		return 0;

	/* The property's value when a script set it. */
	error = csp_slot_nonce(check, &found);
	if (error != 0 || found)
		return error;

	/* The element's nonce attribute. */
	attribute = dom_attribute_ascii(check->request->element, "nonce");
	if (attribute == NULL)
		return 0;
	error = vm_string_to_utf8(attribute, &check->nonce);
	if (error != 0)
		return error;

	/* Succeeded: the nonce is read (empty when the element has none). */
	return 0;
}

/*
 * Gives the digest of the inline text for one algorithm (0 SHA-256, 1 SHA-384, 2 SHA-512) in base64 without padding.
 */
static int
csp_digest(
	struct csp_check *check,
	int algorithm,
	const char **digest)
{
	static const size_t sizes[3] = { 32, 48, 64 };
	unsigned char bytes[64];
	size_t made;
	int error;

	/* Once is enough. */
	if (check->digest_made[algorithm]) {
		*digest = check->digest[algorithm];
		return 0;
	}

	/* The text as UTF-8, which the digest is of. */
	if (!check->utf8_made && check->request->text != NULL) {
		error = wb_units_to_utf8(check->request->text, check->request->text_length, &check->utf8);
		if (error != 0)
			return error;
		check->utf8_made = 1;
	}

	/* The digest, as base64. */
	if (algorithm == 0)
		wb_sha256((const unsigned char *)check->utf8.data, check->utf8.length, bytes);
	else
		wb_sha512((const unsigned char *)check->utf8.data, check->utf8.length, algorithm == 1, bytes);
	made = wb_base64(bytes, sizes[algorithm], check->digest[algorithm]);

	/* The padding is not compared. */
	while (made > 0 && check->digest[algorithm][made - 1U] == '=')
		made--;
	check->digest[algorithm][made] = '\0';
	check->digest_made[algorithm] = 1;
	*digest = check->digest[algorithm];

	/* Succeeded: the digest is ready. */
	return 0;
}

/* Tells whether a source list holds the nonce of the element that asks. */
static int
csp_nonce_matches(
	struct csp_check *check,
	const char *list,
	size_t length,
	int *matches)
{
	int error;

	/* The element's nonce (an element with none matches none). */
	*matches = 0;
	error = csp_element_nonce(check);
	if (error != 0)
		return error;

	/* The list holds it or not. */
	*matches = csp_list_nonce(list, length, wb_buffer_string(&check->nonce), check->nonce.length);

	/* Succeeded: the answer is in matches. */
	return 0;
}

/* Tells whether a source list holds a nonce source of this value (an empty nonce is held by none). */
static int
csp_list_nonce(
	const char *list,
	size_t length,
	const char *nonce,
	size_t nonce_length)
{
	const char *cursor;
	const char *end;
	const char *token;
	size_t token_length;
	int found;

	/* An element with no nonce matches none. */
	if (nonce_length == 0)
		return 0;

	/* Goes through the nonce sources: 'nonce-' value '\'', the value matched in case. */
	cursor = list;
	end = list + length;
	while (csp_next_token(&cursor, end, &token, &token_length)) {
		if (token_length < 8U || token[0] != '\'' || token[token_length - 1U] != '\'')
			continue;
		found = csp_prefix(token + 1, token_length - 2U, "nonce-");
		if (!found || token_length - 8U != nonce_length)
			continue;
		if (memcmp(token + 7, nonce, nonce_length) == 0)
			return 1;
	}

	/* Failed: no nonce source named it. */
	return 0;
}

/* Tells whether a source list holds a hash of the inline text. */
static int
csp_hash_matches(
	struct csp_check *check,
	const char *list,
	size_t length,
	int *matches)
{
	static const char *const prefixes[3] = { "sha256-", "sha384-", "sha512-" };
	const char *cursor;
	const char *end;
	const char *token;
	const char *inner;
	const char *digest;
	size_t token_length;
	size_t inner_length;
	size_t value_length;
	size_t position;
	int algorithm;
	int equal;
	int error;
	char c;

	/* Text that is not there has no hash. */
	*matches = 0;
	if (check->request->text == NULL)
		return 0;

	/* Goes through the hash sources. */
	cursor = list;
	end = list + length;
	while (csp_next_token(&cursor, end, &token, &token_length)) {
		if (token_length < 3U || token[0] != '\'' || token[token_length - 1U] != '\'')
			continue;
		inner = token + 1;
		inner_length = token_length - 2U;
		for (algorithm = 0; algorithm < 3; algorithm++) {
			if (csp_prefix(inner, inner_length, prefixes[algorithm]))
				break;
		}
		if (algorithm == 3)
			continue;

		/* The digest of the text for that algorithm. */
		error = csp_digest(check, algorithm, &digest);
		if (error != 0)
			return error;

		/* The source's value, in either base64 alphabet and with its padding optional, against it. */
		value_length = inner_length - 7U;
		while (value_length > 0 && inner[7U + value_length - 1U] == '=')
			value_length--;
		if (value_length != strlen(digest))
			continue;
		equal = 1;
		for (position = 0; position < value_length; position++) {
			c = inner[7U + position];
			if (c == '-')
				c = '+';
			else if (c == '_')
				c = '/';
			if (c != digest[position]) {
				equal = 0;
				break;
			}
		}
		if (equal) {
			*matches = 1;
			return 0;
		}
	}

	/* Succeeded: no hash source matched. */
	return 0;
}

/*
 * Decides one policy's directive for the request: whether the directive allows the action.
 */
static int
csp_policy_decide(
	struct csp_check *check,
	const struct bind_csp_policy *policy,
	const struct csp_entry *entry,
	int *allowed)
{
	struct net_url self;
	const char *list;
	size_t length;
	unsigned flags;
	int script;
	int parser_created;
	int svg_text;
	int matches;
	int differs;
	int error;

	/* The directive's source list and keywords. */
	list = csp_list(entry, &length);
	flags = entry->flags;
	*allowed = 0;
	check->via_trust = 0;
	script = 0;
	if (check->request->kind == BIND_CSP_SCRIPT_ELEM || check->request->kind == BIND_CSP_SCRIPT_ATTR ||
	    check->request->kind == BIND_CSP_JAVASCRIPT_URL)
		script = 1;

	/* A Trusted Types policy: its name must be listed. */
	if (check->request->kind == BIND_CSP_TRUSTED_POLICY) {
		csp_policy_name_decide(check->request, list, length, allowed);
		return 0;
	}

	/* A string given to a sink: only a directive with the keyword refuses it. */
	if (check->request->kind == BIND_CSP_TRUSTED_SINK) {
		if ((flags & CSP_FOR_SCRIPT) == 0U)
			*allowed = 1;
		return 0;
	}

	/* A string made into code needs 'unsafe-eval'. */
	if (check->request->kind == BIND_CSP_EVAL) {
		if ((flags & CSP_UNSAFE_EVAL) != 0U)
			*allowed = 1;
		return 0;
	}

	/* A module compiled from bytes needs 'wasm-unsafe-eval', or 'unsafe-eval', which covers it. */
	if (check->request->kind == BIND_CSP_WASM) {
		if ((flags & (CSP_UNSAFE_EVAL | CSP_WASM_UNSAFE_EVAL)) != 0U)
			*allowed = 1;
		return 0;
	}

	/* An inline attribute (an event handler, a style attribute) or a javascript: URL: a hash only with 'unsafe-hashes', else 'unsafe-inline' when nothing overrides it. */
	if (check->request->kind == BIND_CSP_SCRIPT_ATTR || check->request->kind == BIND_CSP_STYLE_ATTR ||
	    check->request->kind == BIND_CSP_JAVASCRIPT_URL) {
		if ((flags & CSP_UNSAFE_HASHES) != 0U) {
			error = csp_hash_matches(check, list, length, &matches);
			if (error != 0)
				return error;
			if (matches) {
				*allowed = 1;
				return 0;
			}
		}
		if ((flags & CSP_UNSAFE_INLINE) != 0U && (flags & (CSP_HAS_NONCE | CSP_HAS_HASH)) == 0U) {
			if (!script || (flags & CSP_STRICT_DYNAMIC) == 0U)
				*allowed = 1;
		}
		return 0;
	}

	/* An element's source (a script or a style): its nonce, then the way the parser made it, its hash, its URL. */
	if (check->request->kind == BIND_CSP_SCRIPT_ELEM || check->request->kind == BIND_CSP_STYLE_ELEM) {
		matches = 0;
		if ((flags & CSP_HAS_NONCE) != 0U) {
			error = csp_nonce_matches(check, list, length, &matches);
			if (error != 0)
				return error;
		}
		if (matches) {
			*allowed = 1;
			check->via_trust = 1;
			return 0;
		}

		/* 'strict-dynamic' trusts what a trusted script made, and no host list. */
		if (script && (flags & CSP_STRICT_DYNAMIC) != 0U) {
			/* A source with no element behind it is taken as the parser's, which is the side that closes. */
			parser_created = 1;

			/* A worker's imports have no element and are made by its script, which is trusted. */
			if (check->window != NULL && check->window->worker)
				parser_created = 0;
			if (check->request->element != NULL && (check->request->element->node.flags & DOM_NODE_PARSER_CREATED) == 0U)
				parser_created = 0;

			/* The text of an SVG script is not trusted so: a nonce or a hash lets it in. */
			svg_text = check->request->url == NULL && check->request->element != NULL && check->request->element->ns == DOM_NS_SVG;
			if (!parser_created && !svg_text) {
				*allowed = 1;
				check->via_trust = 1;
				return 0;
			}
		}

		/* An inline source: a hash of its text, or 'unsafe-inline' when nothing overrides it. */
		if (check->request->url == NULL) {
			error = csp_hash_matches(check, list, length, &matches);
			if (error != 0)
				return error;
			if (matches) {
				*allowed = 1;
				return 0;
			}
			if ((flags & CSP_UNSAFE_INLINE) != 0U && (flags & (CSP_HAS_NONCE | CSP_HAS_HASH)) == 0U) {
				if (!script || (flags & CSP_STRICT_DYNAMIC) == 0U)
					*allowed = 1;
			}
			return 0;
		}

		/* An external script under 'strict-dynamic' is refused by its host: the hosts are not looked at. */
		if (script && (flags & CSP_STRICT_DYNAMIC) != 0U)
			return 0;
	}

	/* A worker is made by a script, which 'strict-dynamic' trusts. */
	if (check->request->kind == BIND_CSP_WORKER && (flags & CSP_STRICT_DYNAMIC) != 0U) {
		*allowed = 1;
		return 0;
	}

	/* The rest names a URL, which the list covers or not. */
	error = csp_request_url(check);
	if (error != 0)
		return error;
	if (!check->url_valid)
		return 0;

	/* A form sent to about:blank sends nothing anywhere, and no policy stops it, as other browsers hold. */
	if (check->request->kind == BIND_CSP_FORM) {
		differs = strcmp(check->url.scheme, "about");
		if (differs == 0)
			differs = strcmp(check->url.path, "blank");
		if (differs == 0) {
			*allowed = 1;
			return 0;
		}
	}
	error = csp_self_url(policy, &self);
	if (error != 0)
		return error;
	matches = bind_csp_list_matches(list, length, &check->url, &self, check->request->redirected);
	net_url_release(&self);
	if (matches)
		*allowed = 1;

	/* Succeeded: the directive's answer is in allowed. */
	return 0;
}

/*
 * Judges the making of a Trusted Types policy by a trusted-types directive's
 * list: '*' or the policy's name lets it in, 'none' alone lets nothing in, and
 * a name made before needs 'allow-duplicates'.
 */
static void
csp_policy_name_decide(
	const struct bind_csp_request *request,
	const char *list,
	size_t length,
	int *allowed)
{
	const char *cursor;
	const char *token;
	size_t token_length;
	size_t tokens;
	int listed;
	int duplicates;
	int none;
	int equal;
	int more;

	/* What the list says about the name. */
	cursor = list;
	tokens = 0;
	listed = 0;
	duplicates = 0;
	none = 0;
	for (;;) {
		more = csp_next_token(&cursor, list + length, &token, &token_length);
		if (!more)
			break;
		tokens++;
		equal = csp_equal(token, token_length, "'none'");
		if (equal) {
			none = 1;
			continue;
		}
		equal = csp_equal(token, token_length, "'allow-duplicates'");
		if (equal) {
			duplicates = 1;
			continue;
		}
		equal = csp_equal(token, token_length, "*");
		if (equal) {
			listed = 1;
			continue;
		}
		equal = csp_name_listed(request, token, token_length);
		if (equal)
			listed = 1;
	}

	/* 'none' counts only when it is alone. */
	*allowed = listed;
	if (none && tokens == 1U)
		*allowed = 0;
	if (request->duplicate && !duplicates)
		*allowed = 0;
}

/* Whether a name a directive lists is the policy's (the letters' case counts). */
static int
csp_name_listed(
	const struct bind_csp_request *request,
	const char *token,
	size_t length)
{
	size_t index;

	/* The same characters, one for one. */
	if (length != request->text_length)
		return 0;
	for (index = 0; index < length; index++) {
		if (request->text[index] != (unsigned char)token[index])
			return 0;
	}

	/* Succeeded: the name is listed. */
	return 1;
}

/*
 * Finds the directive of a policy that answers a kind of action: the first of the kind's chain the policy has.
 *
 * position is its place in the chain.  Returns 0 when the policy has none (it allows the action).
 */
static int
csp_pick(
	const struct bind_csp_policy *policy,
	const struct csp_kind *kind,
	int *position)
{
	int index;

	/* Goes down the chain. */
	for (index = 0; index < CSP_CHAIN_MAX && kind->chain[index] >= 0; index++) {
		if (policy->entries[kind->chain[index]].text != NULL) {
			*position = index;
			return 1;
		}
	}

	/* Failed: the policy says nothing of this kind of action. */
	return 0;
}

/*
 * Writes the console's text of a violation.
 */
static int
csp_message(
	struct csp_check *check,
	const struct bind_csp_policy *policy,
	const struct csp_kind *kind,
	int position,
	struct wb_buffer *message)
{
	const struct csp_entry *entry;
	const char *used;
	const char *previous;
	const char *url;
	const char *what;
	const char *ending;
	const char *digest;
	char encoded[100];
	struct wb_buffer shown;
	enum bind_csp_kind action;
	int inline_source;
	int whole;
	int error;

	/* The directive that answered, and what the action was. */
	entry = &policy->entries[kind->chain[position]];
	used = csp_names[kind->chain[position]];
	action = check->request->kind;
	url = check->request->url;
	if (url == NULL)
		url = "";
	inline_source = 0;
	if (check->request->url == NULL)
		inline_source = 1;
	ending = " The action has been blocked.";
	if (policy->report_only)
		ending = " The policy is report-only, so the violation has been logged but no further action has been taken.";
	if (action == BIND_CSP_FORM || action == BIND_CSP_FRAME) {
		if (!policy->report_only)
			ending = " The request has been blocked.";
	}

	/* A Trusted Types policy, by its name. */
	error = 0;
	if (action == BIND_CSP_TRUSTED_POLICY) {
		error = wb_buffer_append_string(message, "Refused to create a TrustedTypePolicy named '");
		if (error == 0 && check->request->text != NULL)
			error = wb_units_to_utf8(check->request->text, check->request->text_length, message);
		if (error == 0)
			error = wb_buffer_printf(message, "' because it violates the following Content Security Policy directive: \"%s\".%s", entry->text, ending);
		return error;
	}

	/* A string given to a sink, in the words of the sink's caller. */
	if (action == BIND_CSP_TRUSTED_SINK) {
		error = wb_buffer_printf(message, "%s%s", check->request->requirement, ending);
		return error;
	}

	/* A string made into code, or a module compiled from bytes: each has its own first sentence, and the same rest. */
	if (action == BIND_CSP_EVAL || action == BIND_CSP_WASM) {
		if (action == BIND_CSP_WASM)
			error = wb_buffer_printf(message, "Compiling or instantiating a WebAssembly module violates the following Content Security policy directive because 'unsafe-eval' is not an allowed source of script: \"%s\".", entry->text);
		else
			error = wb_buffer_printf(message, "Evaluating a string as JavaScript violates the following Content Security Policy directive because 'unsafe-eval' is not an allowed source of script: \"%s\".", entry->text);
		if (error != 0)
			return error;
		if (position > 0) {
			error = wb_buffer_printf(message, " Note that '%s' was not explicitly set, so '%s' is used as a fallback.", csp_names[kind->chain[position - 1]], used);
			if (error != 0)
				return error;
		}
		error = wb_buffer_append_string(message, ending);
		return error;
	}

	/* An inline source, which tells how the policy would have let it in. */
	if (inline_source && (action == BIND_CSP_SCRIPT_ELEM || action == BIND_CSP_SCRIPT_ATTR || action == BIND_CSP_JAVASCRIPT_URL ||
	    action == BIND_CSP_STYLE_ELEM || action == BIND_CSP_STYLE_ATTR)) {
		what = "inline script";
		if (action == BIND_CSP_SCRIPT_ATTR)
			what = "inline event handler";
		else if (action == BIND_CSP_JAVASCRIPT_URL)
			what = "JavaScript URL";
		else if (action == BIND_CSP_STYLE_ELEM || action == BIND_CSP_STYLE_ATTR)
			what = "inline style";
		if (action == BIND_CSP_STYLE_ELEM || action == BIND_CSP_STYLE_ATTR)
			error = wb_buffer_printf(message, "Applying %s violates the following Content Security Policy directive '%s'.", what, entry->text);
		else
			error = wb_buffer_printf(message, "Executing %s violates the following Content Security Policy directive '%s'.", what, entry->text);
		if (error != 0)
			return error;

		/* How it could be let in. */
		if ((entry->flags & (CSP_HAS_NONCE | CSP_HAS_HASH)) != 0U) {
			error = wb_buffer_append_string(message, " Note that 'unsafe-inline' is ignored if either a hash or nonce value is present in the source list.");
		} else {
			/* The hash of the text, padded as a policy writes it. */
			error = csp_digest(check, 0, &digest);
			if (error != 0)
				return error;
			snprintf(encoded, sizeof(encoded), "%s=", digest);
			if (action == BIND_CSP_SCRIPT_ELEM || action == BIND_CSP_STYLE_ELEM)
				error = wb_buffer_printf(message, " Either the 'unsafe-inline' keyword, a hash ('sha256-%s'), or a nonce ('nonce-...') is required to enable inline execution.", encoded);
			else
				error = wb_buffer_append_string(message, " Either the 'unsafe-inline' keyword, a hash, or a nonce is required to enable inline execution.");
		}
		if (error != 0)
			return error;
		if (action == BIND_CSP_SCRIPT_ATTR || action == BIND_CSP_STYLE_ATTR || action == BIND_CSP_JAVASCRIPT_URL) {
			error = wb_buffer_append_string(message, " Note that hashes do not apply to event handlers, style attributes and javascript: navigations unless the 'unsafe-hashes' keyword is present.");
			if (error != 0)
				return error;
		}
	} else {
		/* An action with a URL. */
		what = "Loading the script";
		if (action == BIND_CSP_WORKER)
			what = "Creating a worker from";
		if (action == BIND_CSP_STYLE_ELEM)
			what = "Loading the stylesheet";
		else if (action == BIND_CSP_IMG)
			what = "Loading the image";
		else if (action == BIND_CSP_FONT)
			what = "Loading the font";
		else if (action == BIND_CSP_MEDIA)
			what = "Loading media from";
		else if (action == BIND_CSP_CONNECT)
			what = "Connecting to";
		else if (action == BIND_CSP_OBJECT)
			what = "Loading plugin data from";
		else if (action == BIND_CSP_BASE)
			what = "Setting the document's base URI to";
		else if (action == BIND_CSP_FORM)
			what = "Sending form data to";
		else if (action == BIND_CSP_FRAME)
			what = "Framing";

		/*
		 * A URL is shown as its event shows it (a frame's with a slash after an origin), but a form's, and a worker's
		 * that was not redirected, which are told whole.
		 */
		wb_buffer_init(&shown);
		whole = action == BIND_CSP_FORM;
		if (action == BIND_CSP_WORKER && !check->request->redirected)
			whole = 1;
		if (!whole) {
			if (action == BIND_CSP_FRAME)
				error = csp_frame_uri(check, 1, &shown);
			else
				error = csp_report_uri(check, &shown);
			if (error != 0) {
				wb_buffer_release(&shown);
				return error;
			}
			url = wb_buffer_string(&shown);
		}
		error = wb_buffer_printf(message, "%s '%s' violates the following Content Security Policy directive: \"%s\".", what, url, entry->text);
		wb_buffer_release(&shown);
		if (error != 0)
			return error;
		if (action == BIND_CSP_SCRIPT_ELEM && (entry->flags & CSP_STRICT_DYNAMIC) != 0U) {
			error = wb_buffer_append_string(message, " Note that 'strict-dynamic' is present, so host-based allowlisting is disabled.");
			if (error != 0)
				return error;
		}
	}

	/* Which directive stood in for the one the kind is named by. */
	if (position > 0) {
		previous = csp_names[kind->chain[position - 1]];

		/* A worker's is named by worker-src, whichever stood between it and the one that answered. */
		if (action == BIND_CSP_WORKER)
			previous = "worker-src";
		if (kind->chain[position] == CSP_DEFAULT)
			error = wb_buffer_printf(message, " Note also that '%s' was not explicitly set, so '%s' is used as a fallback.", previous, used);
		else
			error = wb_buffer_printf(message, " Note that '%s' was not explicitly set, so '%s' is used as a fallback.", previous, used);
		if (error != 0)
			return error;
	}

	/* Whether the action was stopped. */
	error = wb_buffer_append_string(message, ending);
	if (error != 0)
		return error;

	/* Succeeded: the text is written. */
	return 0;
}

/* Gives what the event's blockedURI says: inline, eval, the origin of a frame's URL, or the URL as a report may show it. */
static int
csp_blocked_uri(
	struct csp_check *check,
	struct wb_buffer *out)
{
	int error;

	/* A string made into code. */
	if (check->request->kind == BIND_CSP_EVAL) {
		error = wb_buffer_append_string(out, "eval");
		return error;
	}

	/* A module compiled from bytes. */
	if (check->request->kind == BIND_CSP_WASM) {
		error = wb_buffer_append_string(out, "wasm-eval");
		return error;
	}

	/* A Trusted Types policy. */
	if (check->request->kind == BIND_CSP_TRUSTED_POLICY) {
		error = wb_buffer_append_string(out, "trusted-types-policy");
		return error;
	}

	/* A string given to a sink. */
	if (check->request->kind == BIND_CSP_TRUSTED_SINK) {
		error = wb_buffer_append_string(out, "trusted-types-sink");
		return error;
	}

	/* A source that has no URL is inline. */
	if (check->request->url == NULL) {
		error = wb_buffer_append_string(out, "inline");
		return error;
	}

	/* A frame shows its URL only to its own origin. */
	if (check->request->kind == BIND_CSP_FRAME) {
		error = csp_frame_uri(check, 0, out);
		return error;
	}

	/* Any other URL is shown without what it may carry that names its user. */
	error = csp_report_uri(check, out);
	if (error != 0)
		return error;

	/* Succeeded: the blocked URI is written. */
	return 0;
}

/*
 * Gives what the violation of an action that has a URL shows of it (CSP 3 5.4): a web or WebSocket URL without
 * its credentials and fragment, and only the scheme of any other (javascript:, data:, mailto:).  A redirected action
 * shows the URL it asked for: the one reached may tell the page what another origin answered.
 */
static int
csp_report_uri(
	struct csp_check *check,
	struct wb_buffer *out)
{
	struct csp_check asked;
	struct bind_csp_request request;
	int error;

	/* A redirected action's is the URL it asked for. */
	if (check->request->asked != NULL) {
		request = *check->request;
		request.url = request.asked;
		request.asked = NULL;
		csp_check_open(&asked, check->window, &request);
		error = csp_report_uri(&asked, out);
		csp_check_close(&asked);
		return error;
	}

	/* A URL that cannot be read shows nothing. */
	error = csp_request_url(check);
	if (error != 0)
		return error;
	if (!check->url_valid)
		return 0;

	/* The URL as a report shows one. */
	error = csp_report_url(&check->url, 1, out);
	if (error != 0)
		return error;

	/* Succeeded: the URL is written. */
	return 0;
}

/*
 * Writes a URL as a violation shows one (CSP 3 5.4): a web or WebSocket URL
 * without its credentials and fragment, and with query 0 without its query
 * too; only the scheme of any other.
 */
static int
csp_report_url(
	const struct net_url *url,
	int query,
	struct wb_buffer *out)
{
	struct net_url shown;
	char empty[1];
	int differs;
	int web;
	int error;

	/* One of no network scheme says its scheme only. */
	web = net_http_is_web(url->scheme);
	if (!web) {
		differs = strcmp(url->scheme, "ws");
		if (differs != 0)
			differs = strcmp(url->scheme, "wss");
		web = differs == 0;
	}
	if (!web) {
		error = wb_buffer_append_string(out, url->scheme);
		return error;
	}

	/* A web or WebSocket URL, its credentials and fragment left out. */
	empty[0] = '\0';
	shown = *url;
	shown.username = empty;
	shown.password = empty;
	if (!query)
		shown.query = NULL;
	error = net_url_serialize(&shown, 1, out);
	if (error != 0)
		return error;

	/* Succeeded: the URL is written. */
	return 0;
}

/* Writes a URL given as text as csp_report_url does; one that cannot be read shows nothing. */
static int
csp_report_text(
	const char *text,
	size_t length,
	int query,
	struct wb_buffer *out)
{
	struct net_url parsed;
	int error;

	/* Reads the URL. */
	error = net_url_parse(text, length, NULL, &parsed);
	if (error == EINVAL)
		return 0;
	if (error != 0)
		return error;

	/* Writes it as a report shows one. */
	error = csp_report_url(&parsed, query, out);
	net_url_release(&parsed);
	if (error != 0)
		return error;

	/* Succeeded: the URL is written. */
	return 0;
}

/*
 * Gives what a frame's violation shows of its URL: the whole URL when it is of the document's origin (the event
 * without its credentials and fragment), the origin of a web URL of another (with a slash for the console), and
 * nothing for any other URL (data:, blob:).
 */
static int
csp_frame_uri(
	struct csp_check *check,
	int console,
	struct wb_buffer *out)
{
	struct bind_origin origin;
	int error;

	/* A URL that cannot be read, or one of no network scheme, shows nothing. */
	error = csp_request_url(check);
	if (error != 0)
		return error;
	if (!check->url_valid || !net_http_is_web(check->url.scheme))
		return 0;

	/* The document's own origin may see the whole URL, in the event as a report shows one. */
	error = bind_origin_of_url(&check->url, &origin);
	if (error != 0)
		return error;
	if (bind_origin_same(bind_window_origin(check->window), &origin)) {
		if (console)
			error = wb_buffer_append_string(out, check->request->url);
		else
			error = csp_report_uri(check, out);
		return error;
	}

	/* Another origin shows itself only. */
	error = net_url_component(&check->url, NET_URL_ORIGIN, out);
	if (error == 0 && console)
		error = wb_buffer_append_string(out, "/");
	return error;
}

/* Makes a string of a text and adds it to the values of an event. */
static int
csp_event_string(
	struct bind_window *window,
	struct csp_event_values *event,
	const char *text,
	size_t length)
{
	struct vm_string *string;

	/* The string, kept by the collector as soon as it is made. */
	string = vm_string_from_utf8(window->realm->heap, text, length);
	if (string == NULL)
		return ENOMEM;
	event->values[event->filled] = vm_value_cell(string);
	event->filled++;

	/* Succeeded: the string is among the values. */
	return 0;
}

/* Visits the values an event has so far. */
static void
csp_event_trace(
	struct vm_heap *heap,
	void *context)
{
	struct csp_event_values *event;
	size_t index;

	/* Each value made. */
	event = context;
	for (index = 0; index < event->filled; index++)
		vm_heap_visit_value(heap, &event->values[index]);
}

/*
 * Queues the securitypolicyviolation event of a violation as a task of the window.
 *
 * The prelude's hook, called with the event's target (the element, or null for the document) and an array of the
 * event's fields, makes and fires the event.
 */
static int
csp_event_queue(
	struct csp_check *check,
	const struct bind_csp_policy *policy,
	const struct csp_kind *kind,
	const struct csp_entry *entry)
{
	struct bind_window *window;
	struct csp_event_values event;
	struct wb_buffer text;
	struct wb_buffer shown;
	struct bind_timer task;
	const struct vm_script_source *source;
	size_t sample_length;
	double numbers[3];
	size_t position;
	uint32_t line;
	uint32_t column;
	int sampled;
	vm_value target;
	vm_value fields;
	vm_value arguments;
	int error;
	size_t mark;
	size_t slot;
	int traced;

	/* Nothing listens until the prelude has given its hook. */
	window = check->window;
	if (window->violation_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &arguments);
	for (slot = 0; slot < CSP_EVENT_VALUES; slot++)
		event.values[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, event.values, CSP_EVENT_VALUES);
	vm_pin_local(window->realm->heap, &fields);
	vm_pin_local(window->realm->heap, &target);

	/* The values are kept alive while they are made. */
	memset(&event, 0, sizeof(event));
	error = vm_heap_add_tracer(window->realm->heap, csp_event_trace, &event);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);
	traced = 1;
	wb_buffer_init(&text);
	wb_buffer_init(&shown);

	/* The document's URL, as a report shows one. */
	error = bind_document_url(window->document, 0, &text);
	if (error == 0)
		error = csp_report_text(wb_buffer_string(&text), text.length, 1, &shown);
	if (error == 0)
		error = csp_event_string(window, &event, wb_buffer_string(&shown), shown.length);

	/* The referrer is empty. */
	if (error == 0)
		error = csp_event_string(window, &event, "", 0);

	/* What was blocked. */
	if (error == 0) {
		wb_buffer_clear(&text);
		error = csp_blocked_uri(check, &text);
	}
	if (error == 0)
		error = csp_event_string(window, &event, wb_buffer_string(&text), text.length);

	/* The directive that was violated and the one that took effect: the kind's. */
	if (error == 0)
		error = csp_event_string(window, &event, kind->name, strlen(kind->name));
	if (error == 0)
		error = csp_event_string(window, &event, kind->name, strlen(kind->name));

	/* The policy that was violated. */
	if (error == 0)
		error = csp_event_string(window, &event, policy->source, strlen(policy->source));

	/* The script that did it, and where it stands, when one was running. */
	line = 0;
	column = 0;
	if (error == 0) {
		wb_buffer_clear(&text);
		source = vm_script_source_of(vm_running_source(window->realm));
		if (source != NULL && source->url != NULL)
			error = vm_string_to_utf8(source->url, &text);
		if (text.length != 0)
			vm_incumbent_frame_position(window->realm->heap, &line, &column);
	}

	/* The script's URL as a report shows one, without its query, as other browsers leave it out. */
	wb_buffer_clear(&shown);
	if (error == 0 && text.length != 0)
		error = csp_report_text(wb_buffer_string(&text), text.length, 0, &shown);
	if (error == 0)
		error = csp_event_string(window, &event, wb_buffer_string(&shown), shown.length);

	/* The start of the source, when the directive asks for a sample; a policy's name and a sink's string are told always. */
	if (error == 0) {
		wb_buffer_clear(&text);
		sample_length = 0;
		sampled = 0;
		if ((entry->flags & CSP_REPORT_SAMPLE) != 0U || check->request->kind == BIND_CSP_TRUSTED_POLICY ||
		    check->request->kind == BIND_CSP_TRUSTED_SINK)
			sampled = 1;

		/* A sink's sample starts with the sink's name. */
		if (check->request->kind == BIND_CSP_TRUSTED_SINK)
			error = wb_buffer_printf(&text, "%s|", check->request->sink);
		if (error == 0 && sampled && check->request->text != NULL) {
			sample_length = check->request->text_length;
			if (sample_length > CSP_SAMPLE_LENGTH)
				sample_length = CSP_SAMPLE_LENGTH;
			error = wb_units_to_utf8(check->request->text, sample_length, &text);
		}
	}
	if (error == 0)
		error = csp_event_string(window, &event, wb_buffer_string(&text), text.length);

	/* Whether the policy stopped the action. */
	if (error == 0) {
		if (policy->report_only)
			error = csp_event_string(window, &event, "report", 6U);
		else
			error = csp_event_string(window, &event, "enforce", 7U);
	}

	/* The status code of the document's response, and the script's line and column (0 when no script did it). */
	numbers[0] = (double)window->response_status;
	numbers[1] = (double)line;
	numbers[2] = (double)column;
	for (position = 0; position < 3U && error == 0; position++) {
		event.values[event.filled] = vm_value_number(numbers[position]);
		event.filled++;
	}

	/* The fields as an array, with the target before them: the arguments of the hook. */
	target = VM_VALUE_NULL;
	if (error == 0 && check->request->element != NULL && !check->request->target_document)
		error = bind_wrap(window, &check->request->element->node, &target);
	if (error == 0) {
		event.values[event.filled] = target;
		event.filled++;
		error = js_builtin_array(window->realm, event.values, 12U, &fields);
	}
	if (error == 0) {
		event.values[event.filled] = fields;
		event.filled++;
		error = js_builtin_array(window->realm, event.values + 12, 2U, &arguments);
	}
	if (error == 0) {
		event.values[event.filled] = arguments;
		event.filled++;
	}

	/* The task that runs the hook with them, in the window's next round of timers (the identifier 0 is no timer's). */
	if (error == 0) {
		memset(&task, 0, sizeof(task));
		task.id = 0U;
		task.due = window->now;
		task.sequence = window->next_sequence;
		task.callback = vm_value_cell(window->violation_hook);
		task.arguments = arguments;
		if (check->request->kind == BIND_CSP_STYLE_ELEM)
			task.style_violation = 1;
		error = bind_timer_push(window, &task);
		if (error == 0)
			window->next_sequence++;
	}

	/* The values the task holds are the timer's to keep alive now. */
	if (traced)
		vm_heap_remove_tracer(window->realm->heap, csp_event_trace, &event);
	wb_buffer_release(&text);
	wb_buffer_release(&shown);
	if (error != 0)
		return vm_pin_return(window->realm->heap, mark, error);

	/* Succeeded: the event is queued. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/* Reports one policy's violation: the console's line, then the event. */
static int
csp_report(
	struct csp_check *check,
	const struct bind_csp_policy *policy,
	const struct csp_kind *kind,
	int position)
{
	struct wb_buffer message;
	int level;
	int error;

	/* The console's line, an error when the policy stopped the action and a warning when it only reports. */
	wb_buffer_init(&message);
	error = csp_message(check, policy, kind, position, &message);
	if (error != 0) {
		wb_buffer_release(&message);
		return error;
	}
	level = BIND_CONSOLE_ERROR;
	if (policy->report_only)
		level = BIND_CONSOLE_WARN;
	bind_console(check->window, level, wb_buffer_string(&message));
	wb_buffer_release(&message);

	/* The event the page may listen for. */
	error = csp_event_queue(check, policy, kind, &policy->entries[kind->chain[position]]);
	if (error != 0)
		return error;

	/* Succeeded: the violation is told. */
	return 0;
}
