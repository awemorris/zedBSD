/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* Parser-inserted inline modules, deferred until the document is parsed. */

#include "page/page.h"
#include "bind/internal.h"
#include "net/net.h"
#include "base/os-error.h"
#include "base/os-file.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The synthetic root keeps an inline source distinct from every other root. */
struct page_inline_module {
	char *url;
	struct wb_units source;
	/* The document's base URL when an inline root was queued: the base of the module, which import.meta tells (NULL for a root named by src). */
	char *base;
	/* A root named by the script's src: fetched like any dependency, not held here. */
	int external;
	/* The script element of an external root, which hears load or error, and its integrity attribute (NULL when it has none). */
	struct dom_element *element;
	char *integrity;
	/* Whether an external root, and all a root imports, is fetched with credentials (crossorigin="use-credentials"), and by which referrer policy (a NET_REFERRER_*; 0: the document's). */
	int credentials;
	int referrer_policy;
	/* Inserted by a script: it runs as a task of its own, not after the parse. */
	int dynamic;
	/* A policy's nonce or 'strict-dynamic' let the root in: the modules it imports are let in too. */
	int trusted;
	/* What each redirect of an external root's fetch is asked of (bind_csp_script_rules), or NULL. */
	char *rules;
	/* Run at the end of a parse: the end of a later script-created parse does not run it again. */
	int ran;
	/* The element had async: in a frame it waits for no style sheet. */
	int async;
};

/* A module whose fetch was redirected: the URL the graph names it by, and the URL its response came from, which is its base. */
struct page_module_arrival {
	char *url;
	char *base;
};

/* Where a module fetched ahead is: on its way, come (not yet made into a module), or done with. */
enum {
	AHEAD_FLIGHT,
	AHEAD_ARRIVED,
	AHEAD_DONE
};

/* What a walk over the modules a graph loads tells (module_ahead_scan). */
enum {
	AHEAD_GO,
	AHEAD_STOP,
	AHEAD_WAIT
};

/* A module the graph is about to load, fetched ahead of it (and parsed, when its text is a module). */
struct page_module_ahead {
	struct page_modules *modules;
	char *url;
	/* Its place in the order the table was filled in. */
	size_t order;
	int state;
	/* Its request on its way (called back; NULL when none). */
	struct net_request *request;
	/* How its fetch ended, and the response it ended with. */
	int error;
	struct net_response response;
	/* What the view fetched ahead answers for it (nothing is fetched or copied here), and a preload of the view on its way that it waits for. */
	const struct page_prefetched *view;
	struct page_prefetched *preload;
	/* Its request could not be made: the graph fetches it as it does without this. */
	int skip;
	/* The graph fails when it loads it (its fetch, its response or its text). */
	int failed;
	/* The graph has read its response. */
	int taken;
	/* An inline root, whose text the page already holds. */
	int inline_root;
	/* A JSON module: it is fetched here but not parsed. */
	int json;
	/* A policy's nonce or 'strict-dynamic' let in the root it came from. */
	int trusted;
	/* What the root it came from says of its fetch, as in struct page_inline_module. */
	int credentials;
	int referrer_policy;
	/* The call that led to it asked for no cookie (credentials 'omit'), which all it imports takes. */
	int omit;
	/* The module its text made, which the graph takes instead of making it again. */
	struct js_module *parsed;
	/* The entries of what it imports, in the order the graph loads them (struct page_module_ahead *: NULL for one the graph has or fetches itself, &module_ahead_failure where the graph fails). */
	struct wb_vector children;
	/* The last walk that met it, and what it told then. */
	unsigned scan;
	int scanned;
};

/* A call of import() whose module has not run yet. */
struct page_import {
	char *key;
	int json;
	/* A policy's nonce or 'strict-dynamic' let in the script that called it. */
	int trusted;
	/* The table's entry of its module (NULL: the graph has it or fetches it itself). */
	struct page_module_ahead *ahead;
	/* Its promise, a global pin while the entry lives. */
	vm_value promise;
	/* All it loads came: it runs in the next task. */
	int ready;
	/* Another import() of the same module failed with this in the run it waited for (0: none), and the syntax error of it. */
	int failed;
	struct js_syntax_error syntax;
	/* An audio worklet's addModule(): the promise tells 0 (the module ran) or 1 (it could not be fetched). */
	int worklet;
};

/* The child of an entry where the graph fails (an import it cannot load). */
static struct page_module_ahead module_ahead_failure;

static struct bind_window *modules_window(const struct page_modules *m);
static struct vm_realm *modules_realm(const struct page_modules *m);
static int modules_base(const struct page_modules *m, struct wb_buffer *out);
static void modules_release(struct page_modules *m);
static int modules_run(struct page_modules *m, size_t end);
static int modules_fetch(struct page_modules *m);
static int module_resolve(void *context, const char *base, const uint16_t *specifier,
	size_t length, struct wb_buffer *url);
static int module_fetch(void *context, const char *url, struct wb_units *source);
static int module_fetch_checked(struct page_modules *m, const char *url, struct net_response *response);
static int module_take(void *context, const char *url, struct js_module **module);
static int module_fetch_json(void *context, const char *url, struct wb_units *source);
static int module_source(void *context, const char *url, vm_value *source);
static int module_meta(void *context, const char *url, struct vm_object *meta);
static int module_meta_resolve(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int module_json_mime(const struct wb_buffer *type);
static int module_add(struct page_modules *m, struct dom_element *script, int dynamic, char **copy, const struct wb_units *given);
static int module_csp_check(struct page_modules *m, struct dom_element *script, const char *url, const struct wb_units *text, int *root_trusted);
static int module_graph_ensure(struct page_modules *m);
static void module_hold(void *context, int begin);
static int module_report_later(struct page_modules *m, vm_value evaluation);
static int module_report_rejection(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int module_import_wait(struct page_modules *m, vm_value evaluation, vm_value namespace_object, vm_value promise);
static int module_import_namespace(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int module_run_root(struct page_modules *m, const char *url, struct dom_element *element);
static int module_fetch_response(struct page_modules *m, const char *url, const char *rules, struct net_response *response);
static int module_hop_rules(struct page_modules *m, const char *url, int trusted, struct wb_buffer *out);
static int module_fetch_blob(struct page_modules *m, const char *url, struct net_response *response);
static int module_send_fill(struct page_modules *m, const char *url, const char *origin, int credentials, struct wb_buffer *header, struct net_send *send);
static int module_fetch_ahead(struct page_modules *m, const char *url, const char *origin, int credentials, int own, struct net_response *response);
static int module_preload_wait(struct page_modules *m, struct page_prefetched *preload, struct net_response *response);
static int module_refused(struct page_modules *m, const char *url, const char *origin);
static int module_json_policy(struct page_modules *m, const char *url, const char *reached);
static int module_redirect_check(struct page_modules *m, const char *url, const struct net_response *response);
static int module_left_readable(const char *origin, int origin_tainted, const char *headers, size_t length, int credentials);
static int module_arrival_note(struct page_modules *m, const char *url, const char *final_url);
static void module_arrival_forget(struct page_modules *m, const char *url);
static int module_url_same(const char *final_url, const char *url, int *same);
static int module_integrity_ok(const struct page_modules *m, const char *url, const unsigned char *bytes, size_t length);
static int module_root_options(const struct page_modules *m, const char *url, const struct page_module_ahead *from, int *referrer_policy);
static int module_request_origin(struct page_modules *m, const char *url, struct wb_buffer *origin, int *own);
static int module_resolve_url(struct page_modules *m, const char *base, const char *href, struct wb_buffer *url, const char **why);
static const char *module_base_of(const struct page_modules *m, const char *url);
static void import_free(struct page_modules *m, struct page_import *import);
static int import_task_ensure(struct page_modules *m);
static void module_import_detach(struct page_modules *m, size_t index);
static int module_import_error(struct page_modules *m, int status, const struct js_syntax_error *syntax, const char *key);
static int module_import_run(struct page_modules *m, size_t index);
static int module_import_task(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int module_imports_any(const struct page_modules *m, int coming_only);
static void module_imports_check(struct page_modules *m);
static int module_waits(const struct bind_window *window);
static int module_import_call(struct page *page, struct bind_window *window, const char *specifier, const char *base,
	int json, unsigned source_flags, int worklet, vm_value *promise);
static int module_import_worklet_settle(struct page_modules *m, struct page_import *import, int status,
	const struct js_syntax_error *syntax, vm_value evaluation);
static struct page_module_ahead *module_ahead_find(const struct page_modules *m, const char *url);
static void module_ahead_clear(struct page_modules *m);
static void module_ahead_leave(struct page_modules *m);
static int module_ahead_refused(struct page_modules *m, struct bind_window *window, const char *url, int *refused);
static int module_ahead_root(struct page_modules *m, const struct page_inline_module *entry);
static int module_ahead_run(struct page_modules *m);
static int module_ahead_usable(struct page_modules *m, struct page_module_ahead *a, const unsigned char **bytes, size_t *length);
static int module_ahead_wait(struct page_modules *m, struct page_module_ahead *const *roots, size_t count);
static int module_ahead_wait_roots(struct page_modules *m, size_t end);
static int module_ahead_scan(struct page_modules *m, struct page_module_ahead *a, struct page_module_ahead **first);
static int module_ahead_start(struct page_modules *m, const char *url, int json, int trusted, int root, const struct page_module_ahead *from, struct page_module_ahead **made);
static int module_read_prefetched(struct page_modules *m, const char *url, const struct page_prefetched *ahead, const char *origin, int credentials, int own, struct net_response *response);
static int module_ahead_take(struct page_modules *m, const char *url, int own, const char *origin, int credentials, struct net_response *response);
static struct vm_string *module_url_string(struct vm_heap *heap, const char *url);
static int module_specifier_relative(const char *specifier);
static int module_resolve_text(struct page_modules *m, const char *base, const char *href, struct wb_buffer *url);
static int module_ascii_equal(const char *text, const char *lower);
static int module_javascript_mime(const struct wb_buffer *type);
static void module_report(struct page_modules *m, const char *url,
	int status, const struct js_syntax_error *syntax);
static int module_worker_add(struct page_modules *m, const char *name, const uint16_t *units, size_t length, struct page_inline_module **made);
static void module_worker_unloaded(struct page_modules *m, const char *name, int status, const struct js_syntax_error *syntax);

/* Starts the page's ordered parser-inserted module list empty. */
void
page_modules_init(
	struct page *page)
{
	page->modules.page = page;
	wb_vector_init(&page->modules.scripts, sizeof(struct page_inline_module *));
	wb_vector_init(&page->modules.arrivals, sizeof(struct page_module_arrival));
	wb_vector_init(&page->modules.ahead, sizeof(struct page_module_ahead *));
	wb_vector_init(&page->modules.deferred, sizeof(void *));
	wb_vector_init(&page->modules.imports, sizeof(struct page_import *));
	page->modules.import_task = VM_VALUE_UNDEFINED;
	wb_vector_init(&page->frame_modules, sizeof(struct page_modules *));
}

/* Gives the window a module state runs scripts in. */
static struct bind_window *
modules_window(
	const struct page_modules *m)
{
	return m->window != NULL ? m->window : m->page->window;
}

/* Gives the realm a module state's graph is made in. */
static struct vm_realm *
modules_realm(
	const struct page_modules *m)
{
	return m->window != NULL ? m->window->realm : m->page->realm;
}

/* Writes a base URL as a module state keeps it (a local file's path, any other URL as it is); about:blank when it cannot. */
static int
modules_base_text(
	struct net_url *url,
	struct wb_buffer *out)
{
	int status;

	status = net_url_file_path(url, out);
	if (status == EPROTONOSUPPORT || status == ENOENT) {
		wb_buffer_clear(out);
		status = net_url_serialize(url, 0, out);
	}
	net_url_release(url);
	if (status != 0 && status != ENOMEM) {
		wb_buffer_clear(out);
		status = wb_buffer_append_string(out, "about:blank");
	}
	return status;
}

/* Writes the base URL of a module state's document (a local file by its path, as the page's base is). */
static int
modules_base(
	const struct page_modules *m,
	struct wb_buffer *out)
{
	struct net_url url;
	const char *text;
	int status;

	/* The page's own document: its base URL, which is its location unless a <base> says otherwise. */
	if (m->window == NULL) {
		status = page_document_base(m->page, &text);
		if (status != 0)
			return status;
		if (text == NULL)
			return wb_buffer_append_string(out, "about:blank");
		if (text == m->page->base)
			return wb_buffer_append_string(out, text);
		memset(&url, 0, sizeof(url));
		status = net_url_parse(text, strlen(text), NULL, &url);
		if (status != 0) {
			if (status == ENOMEM)
				return status;
			return wb_buffer_append_string(out, "about:blank");
		}
		return modules_base_text(&url, out);
	}

	/* A frame's: its document's. */
	memset(&url, 0, sizeof(url));
	status = bind_reflection_base(m->window->document, &url);
	if (status != 0) {
		if (status == ENOMEM)
			return status;
		return wb_buffer_append_string(out, "about:blank");
	}
	return modules_base_text(&url, out);
}

/*
 * Writes the serialized base URL of a module state's document (a local
 * file's as its file: URL), which its import maps resolve against.
 *
 * Returns 0, or ENOMEM.
 */
int
page_modules_base_url(
	const struct page_modules *modules,
	struct wb_buffer *out)
{
	struct wb_buffer text;
	int absolute;
	int status;

	/* The base as the module state keeps it, a local file by its path. */
	wb_buffer_init(&text);
	status = modules_base(modules, &text);
	if (status == 0) {
		absolute = wb_os_path_is_absolute(wb_buffer_string(&text));
		if (absolute)
			status = net_url_from_file_path(wb_buffer_string(&text), out);
		else
			status = wb_buffer_append_string(out, wb_buffer_string(&text));
	}
	wb_buffer_release(&text);
	if (status != 0)
		return status;

	/* Succeeded: the URL is written. */
	return 0;
}

/*
 * Finds the module state of a window (the page's own for NULL or the page's
 * window), making one for a frame when create is set.
 *
 * ENOENT: a frame has none and none is made (create is 0, or it is detached).
 */
int
page_modules_of(
	struct page *page,
	struct bind_window *window,
	int create,
	struct page_modules **modules)
{
	struct page_modules *m;
	size_t index;
	int status;

	*modules = NULL;
	if (window == NULL || window == page->window) {
		*modules = &page->modules;
		return 0;
	}
	for (index = 0; index < page->frame_modules.count; index++) {
		m = *(struct page_modules **)wb_vector_at(&page->frame_modules, index);
		if (m->window == window) {
			*modules = m;
			return 0;
		}
	}
	if (!create)
		return ENOENT;
	if (window->detached)
		return ENOENT;

	/* A detached frame's state goes first, so the list stays short. */
	page_modules_prune(page);
	m = calloc(1, sizeof(*m));
	if (m == NULL)
		return ENOMEM;
	m->page = page;
	m->window = window;
	wb_vector_init(&m->scripts, sizeof(struct page_inline_module *));
	wb_vector_init(&m->arrivals, sizeof(struct page_module_arrival));
	wb_vector_init(&m->deferred, sizeof(void *));
	wb_vector_init(&m->ahead, sizeof(struct page_module_ahead *));
	wb_vector_init(&m->imports, sizeof(struct page_import *));
	m->import_task = VM_VALUE_UNDEFINED;

	/* The frame's realm is kept while this lives, so its window is not freed under the graph. */
	m->realm_root = &window->realm->cell;
	status = vm_heap_add_root(page->heap, &m->realm_root);
	if (status == 0) {
		status = wb_vector_push(&page->frame_modules, &m);
		if (status != 0)
			vm_heap_remove_root(page->heap, &m->realm_root);
	}
	if (status != 0) {
		wb_vector_release(&m->scripts);
		wb_vector_release(&m->ahead);
		wb_vector_release(&m->imports);
		free(m);
		return status;
	}
	*modules = m;
	return 0;
}

/* Releases a module state: its graph, its roots, and (for a frame's) the state itself. */
static void
modules_release(
	struct page_modules *m)
{
	struct page_inline_module *entry;
	struct page_module_arrival *arrival;
	size_t index;

	page_deferred_release(m);
	wb_vector_release(&m->deferred);
	module_ahead_clear(m);
	wb_vector_release(&m->ahead);
	for (index = 0; index < m->imports.count; index++)
		import_free(m, *(struct page_import **)wb_vector_at(&m->imports, index));
	wb_vector_release(&m->imports);
	if (m->import_task != VM_VALUE_UNDEFINED) {
		vm_unpin_global(m->page->heap, &m->import_task);
		m->import_task = VM_VALUE_UNDEFINED;
	}
	js_module_graph_release(m->graph);
	m->graph = NULL;
	page_import_map_release(m->import_map);
	m->import_map = NULL;
	for (index = 0; index < m->scripts.count; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		wb_units_release(&entry->source);
		free(entry->url);
		free(entry->base);
		free(entry->integrity);
		free(entry->rules);
		if (entry->element != NULL)
			vm_heap_remove_root(m->page->heap, (struct vm_cell **)&entry->element);
		free(entry);
	}
	wb_vector_release(&m->scripts);

	/* Where the redirected modules came from. */
	for (index = 0; index < m->arrivals.count; index++) {
		arrival = wb_vector_at(&m->arrivals, index);
		free(arrival->url);
		free(arrival->base);
	}
	wb_vector_release(&m->arrivals);

	/* A frame's state is an allocation of its own. */
	if (m->window != NULL) {
		vm_heap_remove_root(m->page->heap, &m->realm_root);
		free(m);
	}
}

/* Releases the module states of frames that were removed and run nothing now. */
void
page_modules_prune(
	struct page *page)
{
	struct page_modules *m;
	size_t index;

	index = 0;
	while (index < page->frame_modules.count) {
		m = *(struct page_modules **)wb_vector_at(&page->frame_modules, index);
		if (!m->window->detached || m->busy != 0) {
			index++;
			continue;
		}
		modules_release(m);
		*(struct page_modules **)wb_vector_at(&page->frame_modules, index) =
		    *(struct page_modules **)wb_vector_at(&page->frame_modules, page->frame_modules.count - 1U);
		page->frame_modules.count--;
	}
}

/* Removes all module roots before the page's realm and heap are freed. */
void
page_modules_release(
	struct page *page)
{
	struct page_modules *m;
	size_t index;

	for (index = 0; index < page->frame_modules.count; index++) {
		m = *(struct page_modules **)wb_vector_at(&page->frame_modules, index);
		modules_release(m);
	}
	wb_vector_release(&page->frame_modules);
	modules_release(&page->modules);
}

/* Saves one inline parser script's source without running it during parsing. */
int
page_module_enqueue(
	struct page *page,
	struct bind_window *window,
	struct dom_element *script)
{
	struct page_modules *m;
	int status;

	status = page_modules_of(page, window, 1, &m);
	if (status == ENOENT)
		return 0;
	if (status != 0)
		return status;
	status = module_add(m, script, 0, NULL, NULL);

	/* A window's modules start coming as the parser reaches them. */
	if (status == 0)
		status = modules_fetch(m);
	return status;
}

/*
 * Saves a module script a DOM operation inserted; *url is a copy of its root's
 * URL (NULL when its src names none).  An inline one runs given, or its
 * children's text when given is NULL.
 */
int
page_module_prepare(
	struct page *page,
	struct bind_window *window,
	struct dom_element *script,
	char **url,
	const struct wb_units *given)
{
	struct page_modules *m;
	int status;

	*url = NULL;
	status = page_modules_of(page, window, 1, &m);
	if (status == ENOENT)
		return 0;
	if (status != 0)
		return status;
	return module_add(m, script, 1, url, given);
}

/*
 * Asks the policies of the module state's window whether a module script (its URL, or its inline text) may load.
 *
 * root_trusted is given for a script an element named: it is set to whether a policy's nonce or 'strict-dynamic'
 * let the script in (the modules it imports are then let in too).  Returns 0 when it may, EACCES when a policy
 * refuses it, or ENOMEM.
 */
static int
module_csp_check(
	struct page_modules *m,
	struct dom_element *script,
	const char *url,
	const struct wb_units *text,
	int *root_trusted)
{
	struct bind_csp_request request;
	struct bind_window *window;
	struct wb_buffer from_path;
	const char *named;
	int allowed;
	int trusted;
	int status;

	/* A window under no policy lets every module load. */
	if (root_trusted != NULL)
		*root_trusted = 0;
	window = modules_window(m);
	if (window == NULL || window->csp_count == 0)
		return 0;

	/* A local file's path is named by its file: URL, which the policies' sources are matched against. */
	wb_buffer_init(&from_path);
	named = url;
	status = 0;
	if (url != NULL && wb_os_path_is_absolute(url)) {
		status = net_url_from_file_path(url, &from_path);
		if (status == 0)
			named = wb_buffer_string(&from_path);
	}
	allowed = 1;
	trusted = 0;

	/* A worker's own static import is asked of worker-src (its maker's policies are in force then); another of script-src. */
	if (status == 0 && m->loading_worker) {
		memset(&request, 0, sizeof(request));
		request.kind = BIND_CSP_WORKER;
		request.url = named;
		status = bind_csp_check(window, &request, &allowed, NULL);
	} else if (status == 0) {
		status = bind_csp_check_script(window, script, named, text != NULL ? text->data : NULL, text != NULL ? text->length : 0, 0, &allowed, &trusted);
	}
	wb_buffer_release(&from_path);
	if (status != 0)
		return status;
	if (!allowed)
		return EACCES;
	if (root_trusted != NULL && trusted && script != NULL)
		*root_trusted = 1;
	return 0;
}

/* Saves one module script's root (its source, or its src's URL) in the page's list; a copy of the root's URL goes to *copy when it is given. */
static int
module_add(
	struct page_modules *m,
	struct dom_element *script,
	int dynamic,
	char **copy,
	const struct wb_units *given)
{
	struct page_inline_module *entry;
	const struct dom_character_data *data;
	struct dom_node *child;
	struct wb_buffer url;
	struct wb_buffer href;
	struct wb_buffer base_text;
	struct wb_buffer rules;
	struct vm_string *source;
	const char *base;
	const char *fragment;
	size_t integrity;
	int blank;
	int status;

	if (copy != NULL)
		*copy = NULL;

	/* The document's base URL, which a root's src resolves against and an inline root keeps. */
	wb_buffer_init(&base_text);
	status = modules_base(m, &base_text);
	if (status != 0) {
		wb_buffer_release(&base_text);
		return status;
	}
	base = wb_buffer_string(&base_text);
	entry = calloc(1, sizeof(*entry));
	if (entry == NULL) {
		wb_buffer_release(&base_text);
		return ENOMEM;
	}
	entry->dynamic = dynamic;
	entry->async = dom_attribute_ascii(script, "async") != NULL;
	entry->referrer_policy = bind_element_referrer_policy(script);
	wb_units_init(&entry->source);
	wb_buffer_init(&url);
	status = 0;

	/* What an inline root says of credentials holds for its imports too. */
	for (integrity = 0; status == 0 && integrity < script->attribute_count; integrity++) {
		if (script->attributes[integrity].ns != DOM_NS_NONE ||
		    !vm_string_equal_ascii(script->attributes[integrity].name, "crossorigin"))
			continue;
		wb_buffer_init(&href);
		status = vm_string_to_utf8(script->attributes[integrity].value, &href);
		if (status == 0)
			entry->credentials = module_ascii_equal(wb_buffer_string(&href), "use-credentials");
		wb_buffer_release(&href);
	}

	/* An external root is the resolved src (an SVG script's href), which the graph fetches when it runs. */
	source = dom_script_source(script);
	if (source != NULL) {
		wb_buffer_init(&href);
		if (status == 0)
			status = vm_string_to_utf8(source, &href);
		blank = status == 0 && page_url_blank(wb_buffer_string(&href));
		if (status == 0 && !blank)
			status = page_resolve_location(base, wb_buffer_string(&href), &url);
		if (status == 0 && !blank)
			status = bind_csp_upgrade(script->node.document->view, &url);
		wb_buffer_release(&href);
		if (status == 0) {
			entry->url = strdup(blank ? "" : wb_buffer_string(&url));
			entry->external = 1;

			/* An inserted script's entry in the page's script table keeps its element alive, not this one. */
			if (!dynamic)
				entry->element = script;
			if (entry->url == NULL)
				status = ENOMEM;

			/* A policy may refuse the root: it is then no module to run (a script inserted by DOM operations hears error). */
			if (status == 0 && !blank)
				status = module_csp_check(m, script, entry->url, NULL, &entry->trusted);

			/* What its redirects are asked of, as the policies are when it is named. */
			if (status == 0 && !blank) {
				wb_buffer_init(&rules);
				status = bind_csp_script_rules(modules_window(m), script, &rules);
				if (status == 0 && rules.length != 0) {
					entry->rules = strdup(wb_buffer_string(&rules));
					if (entry->rules == NULL)
						status = ENOMEM;
				}
				wb_buffer_release(&rules);
			}
		}
		for (integrity = 0; status == 0 && integrity < script->attribute_count; integrity++) {
			if (script->attributes[integrity].ns != DOM_NS_NONE ||
			    !vm_string_equal_ascii(script->attributes[integrity].name, "integrity"))
				continue;
			wb_buffer_init(&href);
			status = vm_string_to_utf8(script->attributes[integrity].value, &href);
			if (status == 0) {
				entry->integrity = strdup(wb_buffer_string(&href));
				if (entry->integrity == NULL)
					status = ENOMEM;
			}
			wb_buffer_release(&href);
		}
		if (status == 0 && copy != NULL) {
			*copy = strdup(entry->url);
			if (*copy == NULL)
				status = ENOMEM;
		}

		/* The script element is kept for the load or error it will hear; the entry is a separate allocation, so its slot stays put. */
		if (status == 0 && entry->element != NULL)
			status = vm_heap_add_root(m->page->heap, (struct vm_cell **)&entry->element);
		if (status == 0) {
			status = wb_vector_push(&m->scripts, &entry);
			if (status != 0 && entry->element != NULL)
				vm_heap_remove_root(m->page->heap, (struct vm_cell **)&entry->element);
		}
		wb_buffer_release(&url);
		wb_buffer_release(&base_text);
		if (status != 0) {
			if (copy != NULL) {
				free(*copy);
				*copy = NULL;
			}
			wb_units_release(&entry->source);
			free(entry->url);
			free(entry->integrity);
			free(entry->rules);
			free(entry);
		}

		/* A src that does not resolve is no module to run. */
		if (status == EINVAL || status == ENOENT || status == EACCES) {
			if (!dynamic)
				page_render_block_done(m->page, script);
			return 0;
		}
		return status;
	}
	/* The inline source: the text given, or else the children's. */
	if (given != NULL) {
		if (status == 0)
			status = wb_units_append(&entry->source, given->data, given->length);
	} else {
		for (child = script->node.first_child; child != NULL && status == 0; child = child->next) {
			if (child->type != DOM_TEXT && child->type != DOM_CDATA_SECTION)
				continue;
			data = (const struct dom_character_data *)child;
			status = wb_units_append(&entry->source, data->data.data, data->data.length);
		}
	}

	/* A policy may refuse an inline root: it is then no module to run. */
	if (status == 0)
		status = module_csp_check(m, script, NULL, &entry->source, &entry->trusted);
	if (status == EACCES) {
		wb_buffer_release(&url);
		wb_buffer_release(&base_text);
		wb_units_release(&entry->source);
		free(entry);
		if (!dynamic)
			page_render_block_done(m->page, script);
		return 0;
	}

	/* A fragment identifies each root while relative imports retain the document URL. */
	fragment = strchr(base, '#');
	if (status == 0 && fragment != NULL)
		status = wb_buffer_printf(&url, "%.*s#zedbsd-inline-module-%lu",
		    (int)(fragment - base), base, (unsigned long)m->scripts.count);
	else if (status == 0)
		status = wb_buffer_printf(&url, "%s#zedbsd-inline-module-%lu",
		    base, (unsigned long)m->scripts.count);
	if (status == 0) {
		entry->url = strdup(wb_buffer_string(&url));
		if (entry->url == NULL)
			status = ENOMEM;
	}
	if (status == 0) {
		entry->base = strdup(base);
		if (entry->base == NULL)
			status = ENOMEM;
	}
	if (status == 0 && copy != NULL) {
		*copy = strdup(entry->url);
		if (*copy == NULL)
			status = ENOMEM;
	}
	if (status == 0) {
		entry->element = script;
		status = vm_heap_add_root(m->page->heap, (struct vm_cell **)&entry->element);
	}
	if (status == 0) {
		status = wb_vector_push(&m->scripts, &entry);
		if (status != 0)
			vm_heap_remove_root(m->page->heap, (struct vm_cell **)&entry->element);
	}
	wb_buffer_release(&url);
	wb_buffer_release(&base_text);
	if (status != 0) {
		if (copy != NULL) {
			free(*copy);
			*copy = NULL;
		}
		wb_units_release(&entry->source);
		free(entry->url);
		free(entry->base);
		free(entry);
	}
	return status;
}

/* Runs a window's queued modules after parsing, then leaves their graph alive with the window. */
int
page_modules_run(
	struct page *page,
	struct bind_window *window)
{
	struct page_modules *m;
	int status;

	status = page_modules_of(page, window, 0, &m);
	if (status == ENOENT)
		return 0;
	if (status != 0)
		return status;
	return modules_run(m, SIZE_MAX);
}

/*
 * Runs the parser-inserted modules of a window among the first end of its list that have not run: a deferred
 * script waits for the modules the parser queued before it, as both wait in one list in document order.
 */
int
page_modules_run_before(
	struct page *page,
	struct bind_window *window,
	size_t end)
{
	struct page_modules *m;
	int status;

	/* A frame with no module state queued none. */
	status = page_modules_of(page, window, 0, &m);
	if (status == ENOENT)
		return 0;
	if (status != 0)
		return status;
	return modules_run(m, end);
}

/* Runs the parser-inserted modules among the first end of a module state's list that have not run. */
static int
modules_run(
	struct page_modules *m,
	size_t end)
{
	struct page_inline_module *entry;
	unsigned opens;
	size_t index;
	int status;

	if (m->scripts.count == 0 || end == 0)
		return 0;
	status = module_graph_ensure(m);
	if (status != 0)
		return status;

	/* The modules the roots import are fetched together (what has not come yet) before the first of them runs. */
	m->ahead_users++;
	status = 0;
	for (index = 0; status == 0 && index < m->scripts.count && index < end; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		if (!entry->dynamic && !entry->ran)
			status = module_ahead_root(m, entry);
	}
	if (status == 0)
		status = module_ahead_wait_roots(m, end);
	if (status != 0) {
		module_ahead_leave(m);
		return status;
	}

	/* A script inserted a module runs as a task of its own: the ones the parser queued run here. */
	opens = modules_window(m)->stream_opens;
	for (index = 0; index < m->scripts.count && index < end; index++) {

		/* A module that opened its document stops the run: the ones its new parse queues run at its end. */
		if (modules_window(m)->stream_opens != opens)
			break;

		/* A module that removed its own frame stops the rest of its document's modules. */
		if (m->window != NULL && m->window->detached)
			break;
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		if (entry->dynamic || entry->ran)
			continue;
		entry->ran = 1;
		status = module_run_root(m, entry->url, entry->external ? entry->element : NULL);

		/* It ran or failed: the rendering waits for it no more. */
		page_render_block_done(m->page, entry->element);
		if (status != 0)
			break;
	}
	module_ahead_leave(m);

	/* Once every root the parser queued ran, the fetch of their modules is over. */
	if (m->fetching) {
		for (index = 0; index < m->scripts.count; index++) {
			entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
			if (!entry->dynamic && !entry->ran)
				break;
		}
		if (index == m->scripts.count) {
			m->fetching = 0;
			module_ahead_leave(m);
		}
	}
	return status;
}

/* Tells the first parser module among the first end of a state's list that has not run, or SIZE_MAX. */
size_t
page_modules_next(
	const struct page_modules *m,
	size_t end)
{
	const struct page_inline_module *entry;
	size_t index;

	/* In the order the parser queued them. */
	for (index = 0; index < m->scripts.count && index < end; index++) {
		entry = *(struct page_inline_module *const *)wb_vector_at(&m->scripts, index);
		if (!entry->dynamic && !entry->ran)
			return index;
	}
	return SIZE_MAX;
}

/* Tells whether a module the graph of a queued root will load is still on its way (one not fetched ahead is not). */
int
page_modules_coming(
	struct page_modules *m,
	size_t index)
{
	const struct page_inline_module *entry;
	int result;

	/* A walk of its own over what was fetched ahead. */
	entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
	m->ahead_scan++;
	result = module_ahead_scan(m, module_ahead_find(m, entry->url), NULL);
	return result == AHEAD_WAIT;
}

/* Tells whether a queued module's element had async. */
int
page_modules_async(
	const struct page_modules *m,
	size_t index)
{
	const struct page_inline_module *entry;

	entry = *(struct page_inline_module *const *)wb_vector_at(&m->scripts, index);
	return entry->async;
}

/* Drops a window's parser-inserted modules that have not run: a script opened its document before they did. */
void
page_modules_drop(
	struct page_modules *m)
{
	struct page_inline_module *entry;
	size_t index;

	for (index = 0; index < m->scripts.count; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		if (!entry->dynamic)
			entry->ran = 1;
	}
	if (m->fetching) {
		m->fetching = 0;
		module_ahead_leave(m);
	}
}

/* Runs the module graph rooted at a URL a script inserted (its script element hears load or error when it is given). */
int
page_module_run(
	struct page *page,
	struct bind_window *window,
	const char *url,
	struct dom_element *element)
{
	struct page_modules *m;
	int status;

	status = page_modules_of(page, window, 1, &m);
	if (status == ENOENT)
		return 0;
	if (status != 0)
		return status;
	return module_run_root(m, url, element);
}

/*
 * Loads and runs the module script a worker was given (its text; mime is its
 * Content-Type; credentials is a BIND_CREDENTIALS_* for what it imports).
 * *loaded says whether it and all it imports came and linked: when not,
 * nothing ran, and the console was told why.  An exception of a script is
 * reported as any other.  headers (NULL: none) are the header lines of the
 * script's response, whose policies the script runs under once its imports are
 * loaded.  A script that awaits at its top level, or imports one that does, is
 * left running: its failure is reported when it comes.
 *
 * Returns 0, ENOMEM or VM_TERMINATED.
 */
int
page_run_worker_module(
	struct page *page,
	const char *url,
	const uint16_t *units,
	size_t length,
	const char *mime,
	int credentials,
	const char *headers,
	int *loaded)
{
	struct page_modules *m;
	struct page_inline_module *entry;
	struct page_module_ahead *ahead;
	struct js_syntax_error syntax;
	struct bind_window *window;
	struct vm_cover cover;
	struct wb_buffer type;
	struct wb_buffer name;
	struct wb_buffer refusal;
	vm_value evaluation;
	size_t mark;
	int javascript;
	int linked;
	int checked;
	int status;

	/* What the script's imports are fetched with. */
	*loaded = 0;
	m = &page->modules;
	m->import_credentials = credentials;
	window = modules_window(m);

	/* A script whose type is not JavaScript is no module. */
	wb_buffer_init(&type);
	status = wb_buffer_append_string(&type, mime);
	if (status != 0)
		return status;
	javascript = module_javascript_mime(&type);
	wb_buffer_release(&type);
	if (!javascript) {
		wb_buffer_init(&refusal);
		status = wb_buffer_printf(&refusal,
		    "Failed to load module script: The server responded with a MIME type of \"%s\", which is not JavaScript.", mime);
		if (status == 0)
			bind_console(window, BIND_CONSOLE_ERROR, wb_buffer_string(&refusal));
		wb_buffer_release(&refusal);
		return status;
	}

	/* The name the graph gives the root (a local file's by its path). */
	wb_buffer_init(&name);
	status = page_resolve_location(url, url, &name);
	if (status != 0) {
		wb_buffer_release(&name);
		if (status == ENOMEM)
			return status;
		bind_console(window, BIND_CONSOLE_ERROR, "Failed to load module script: its address does not parse.");
		return 0;
	}

	/* The root, whose text the page holds, and the graph. */
	status = module_worker_add(m, wb_buffer_string(&name), units, length, &entry);
	if (status == 0)
		status = module_graph_ensure(m);
	if (status != 0) {
		wb_buffer_release(&name);
		return status;
	}

	/*
	 * What the root imports is fetched together first; the graph is not released while a script runs.  While it loads,
	 * the window is under its maker's policies, which judge the imports by worker-src.
	 */
	m->busy++;
	m->ahead_users++;
	m->loading_worker = 1;
	status = module_ahead_root(m, entry);
	if (status == 0) {
		ahead = module_ahead_find(m, wb_buffer_string(&name));
		status = module_ahead_wait(m, &ahead, 1);
	}

	/* The graph runs; document.write is ignored in it and in the microtasks it leaves. */
	memset(&syntax, 0, sizeof(syntax));
	window->ignore_writes++;
	page->ignore_writes++;

	/* The graph is loaded and linked, then the policies of the worker's own response replace the maker's. */
	if (status == 0)
		status = js_module_graph_load(m->graph, wb_buffer_string(&name), &syntax);
	m->loading_worker = 0;
	if (status == 0 && headers != NULL) {
		bind_csp_release(window);
		status = page_policy_install_worker(window, headers, strlen(headers), url);
	}

	/* What it evaluates is under them; the promise of an evaluation that waits stays pinned until it has a reaction. */
	mark = vm_pin_enter(page->heap);
	vm_pin_local(page->heap, &evaluation);
	if (status == 0) {
		cover = vm_cover_task_begin(page->heap);
		status = js_module_graph_run_covered(cover, m->graph, wb_buffer_string(&name), &syntax, &evaluation);
		vm_cover_task_end(page->heap, cover);
	}
	module_ahead_leave(m);

	/* A script's exception is reported as one; a graph that did not load is told to the console only. */
	if (status == 0) {
		*loaded = 1;
	} else if (status != ENOMEM && status != VM_TERMINATED) {
		linked = 0;
		if (status == VM_THROWN)
			linked = js_module_graph_linked(m->graph, wb_buffer_string(&name));
		if (linked) {
			*loaded = 1;
			bind_report_exception(window, modules_realm(m)->exception);
			modules_realm(m)->exception = VM_VALUE_UNDEFINED;
		} else {
			module_worker_unloaded(m, wb_buffer_string(&name), status, &syntax);
		}
		status = 0;
	}

	/* A failure of an evaluation that waits is reported when it comes; the reaction is there before the microtasks run. */
	if (status == 0 && evaluation != VM_VALUE_UNDEFINED)
		status = module_report_later(m, evaluation);
	vm_pin_leave(page->heap, mark);

	/* The microtasks the script left. */
	if (*loaded && status == 0) {
		cover = vm_cover_task_begin(page->heap);
		checked = bind_checkpoint_covered(cover, window);
		vm_cover_task_end(page->heap, cover);
		if (checked == ENOMEM || checked == VM_TERMINATED)
			status = checked;
	}

	/* The graph has the module now: the root's text is not read again. */
	wb_units_release(&entry->source);
	wb_units_init(&entry->source);
	window->ignore_writes--;
	page->ignore_writes--;
	m->busy--;
	wb_buffer_release(&name);
	return status;
}

/* Makes a window's module graph when it has none. */
static int
module_graph_ensure(
	struct page_modules *m)
{
	int status;

	if (m->graph != NULL)
		return 0;
	status = js_module_graph_create(modules_realm(m), module_resolve, module_fetch,
	    m, &m->graph);
	if (status != 0)
		return status;
	status = js_module_graph_set_json_fetch(m->graph, module_fetch_json);
	if (status != 0)
		return status;
	status = js_module_graph_set_source(m->graph, module_source);
	if (status != 0)
		return status;
	status = js_module_graph_set_meta(m->graph, module_meta);
	if (status != 0)
		return status;
	status = js_module_graph_set_hold(m->graph, module_hold);
	if (status != 0)
		return status;
	return js_module_graph_set_take(m->graph, module_take);
}

/* Keeps a window's graph, as a run of its own does, while the graph goes on after an awaited module ends. */
static void
module_hold(
	void *context,
	int begin)
{
	struct page_modules *m;

	/* The graph is not released while the count is not zero, even when a script removes its own frame. */
	m = context;
	if (begin) {
		m->busy++;
	} else {
		m->busy--;
	}
}

/* Reports the failure of an evaluation that waits, when it comes. */
static int
module_report_later(
	struct page_modules *m,
	vm_value evaluation)
{
	struct vm_function *function;
	struct vm_realm *realm;
	vm_value rejected;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	realm = modules_realm(m);
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &evaluation);
	vm_pin_local(realm->heap, &rejected);

	/* A reaction to the rejection alone: a fulfilled evaluation has nothing to tell. */
	status = js_builtin_function(realm, "", 1, module_report_rejection, NULL, &function);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	rejected = vm_value_cell(function);
	status = vm_promise_then(realm, evaluation, VM_VALUE_UNDEFINED, rejected, VM_VALUE_UNDEFINED, VM_VALUE_EMPTY, VM_VALUE_EMPTY);

	/* Succeeded or not, the slots are given back. */
	return vm_pin_return(realm->heap, mark, status);
}

/* The reaction that reports an evaluation's failure to its window, as a failure of the script at the call is. */
static int
module_report_rejection(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;

	/* A window that is gone hears nothing. */
	window = bind_window_of(realm);
	if (window != NULL && !window->detached)
		bind_report_exception_at(window, js_argument(args, count, 0), 1U, 1U);

	/* Succeeded: the failure is told. */
	return 0;
}

/*
 * Gives the metadata of a module's code: a module fetched from a URL says it
 * is from there, and imports resolve against it.  An inline module is named by
 * the document's URL (trusted when a policy let it in), and its imports
 * resolve against the document's base URL as it was when the module was queued.
 */
static int
module_source(
	void *context,
	const char *url,
	vm_value *source)
{
	struct page_inline_module *entry;
	struct vm_script_source *made;
	struct vm_string *text;
	struct page_modules *m;
	struct vm_realm *realm;
	const char *base;
	size_t index;

	/* An inline module's root has no URL of its own: it is named by the document's URL, and is trusted when a policy let in the script that loads it. */
	m = context;
	realm = modules_realm(m);
	*source = VM_VALUE_UNDEFINED;
	for (index = 0; index < m->scripts.count; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		if (!entry->external && strcmp(entry->url, url) == 0) {
			if (modules_window(m) == NULL)
				return 0;
			return bind_inline_source_flagged(modules_window(m),
			    (m->loading_trusted && modules_window(m)->csp_count != 0) ? VM_SOURCE_CSP_TRUSTED : 0U, entry->base, source);
		}
	}

	/* Any other module is at the URL its response came from (an absolute one); its errors are not muted, as modules are read with CORS. */
	base = module_base_of(m, url);
	text = module_url_string(realm->heap, base);
	if (text == NULL)
		return ENOMEM;
	made = vm_script_source_create(realm->heap, text, text, m->loading_trusted ? VM_SOURCE_CSP_TRUSTED : 0U);
	if (made == NULL)
		return ENOMEM;

	/* Succeeded: the metadata. */
	*source = vm_value_cell(made);
	return 0;
}

/*
 * Defines the properties of a module's import.meta: url, the base URL of
 * the module (the URL it was fetched from; for an inline module, the
 * document's base URL when it was queued), then resolve, which resolves a
 * specifier against that URL.
 */
static int
module_meta(
	void *context,
	const char *url,
	struct vm_object *meta)
{
	struct vm_function *resolve;
	struct vm_string *text;
	struct page_modules *m;
	struct vm_realm *realm;
	const char *base;
	vm_value meta_value;
	size_t mark;
	int status;

	/* An inline module's base is the document's; any other module is at its URL. */
	m = context;
	realm = modules_realm(m);
	base = module_base_of(m, url);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	meta_value = vm_value_cell(meta);
	vm_pin_argument(realm->heap, &meta_value);

	/* A local file is named by its path: its URL is a file: one. */
	text = module_url_string(realm->heap, base);
	if (text == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = js_builtin_value(realm, vm_object_of(meta_value), "url", vm_value_cell(text), VM_PROPERTY_DEFAULT);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The function keeps the URL it resolves against. */
	resolve = vm_function_create_native(realm, "resolve", 1, module_meta_resolve);
	if (resolve == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	resolve->data = vm_value_cell(text);
	vm_heap_barrier(realm->heap, &resolve->object.cell, text);
	status = js_builtin_value(realm, vm_object_of(meta_value), "resolve", vm_value_cell(resolve), VM_PROPERTY_DEFAULT);

	/* Gives the answer back. */
	return vm_pin_return(realm->heap, mark, status);
}

/* import.meta.resolve: resolves a module specifier as an import does, import maps and all, throwing a TypeError when it names no URL. */
static int
module_meta_resolve(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct page_modules *m;
	struct wb_buffer base;
	struct wb_buffer text;
	struct wb_buffer out;
	struct wb_buffer message;
	struct vm_string *specifier;
	struct vm_string *made;
	const char *why;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The specifier as a string, and the URL of the module as UTF-8. */
	*result = VM_VALUE_UNDEFINED;
	status = vm_to_string(realm, js_argument(args, count, 0), &specifier);
	if (status != 0)
		return status;
	wb_buffer_init(&text);
	wb_buffer_init(&base);
	wb_buffer_init(&out);
	status = vm_string_to_utf8(specifier, &text);
	if (status == 0)
		status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(js_builtin_callee(realm)->data), &base);
	if (status != 0)
		goto done;

	/* The maps of the realm's window apply; a window that is gone has none. */
	m = NULL;
	window = bind_window_of(realm);
	if (window != NULL && window->host.context != NULL) {
		status = page_modules_of(window->host.context, window, 1, &m);
		if (status == ENOENT) {
			m = NULL;
			status = 0;
		}
	}
	if (status != 0)
		goto done;

	/* The URL, resolved as an import of the module's would be. */
	status = page_import_map_resolve(m, wb_buffer_string(&base), wb_buffer_string(&text), &out, &why);
	if (status != 0 && status != ENOMEM) {
		wb_buffer_init(&message);
		status = wb_buffer_append_string(&message, "Failed to resolve module specifier");
		if (status == 0 && why != NULL)
			status = wb_buffer_printf(&message, ": %s", why);
		if (status == 0)
			status = vm_throw_error(realm, VM_ERROR_TYPE, wb_buffer_string(&message));
		wb_buffer_release(&message);
		goto done;
	}
	if (status != 0)
		goto done;
	made = vm_string_from_utf8(realm->heap, wb_buffer_string(&out), out.length);
	if (made == NULL) {
		status = ENOMEM;
		goto done;
	}
	*result = vm_value_cell(made);

done:
	wb_buffer_release(&out);
	wb_buffer_release(&base);
	wb_buffer_release(&text);
	return status;
}

/* Runs one root's graph, reports its failure, tells its script element, and lets the microtasks run. */
static int
module_run_root(
	struct page_modules *m,
	const char *url,
	struct dom_element *element)
{
	struct page_inline_module *entry;
	struct page_inline_module *found;
	struct page_module_ahead *ahead;
	struct js_syntax_error syntax;
	struct dom_element *target;
	struct bind_window *window;
	struct vm_cover cover;
	vm_value kept_realm;
	vm_value kept_target;
	vm_value evaluation;
	const char *event_type;
	size_t index;
	size_t mark;
	int saved;
	int canceled;
	int blank;
	int own;
	int is_external;
	int parsed_or_ran;
	int status;

	/* A document whose sandbox (its own or inherited) lacks allow-scripts runs no module, whatever asked for it. */
	window = modules_window(m);
	if ((window->sandbox & BIND_SANDBOX_SCRIPTS) != 0)
		return 0;

	status = module_graph_ensure(m);
	if (status != 0)
		return status;

	/* The graph is not released while a script it runs removes its own frame. */
	m->busy++;

	/* What the graph loads is trusted when the policies let this root in by a nonce or 'strict-dynamic'. */
	saved = m->loading_trusted;
	m->loading_trusted = 0;
	found = NULL;
	for (index = 0; index < m->scripts.count; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		if (element != NULL && entry->element == element) {
			found = entry;
			break;
		}
		if (found == NULL && strcmp(entry->url, url) == 0)
			found = entry;
	}
	if (found != NULL)
		m->loading_trusted = found->trusted;

	/* A src that names nothing has no URL: nothing is fetched and the element hears error. */
	blank = url[0] == '\0';

	/* What the root imports is fetched together first (a root a parse queued is in the table already). */
	m->ahead_users++;
	status = 0;
	if (!blank && found != NULL)
		status = module_ahead_root(m, found);
	if (status == 0 && !blank) {
		ahead = module_ahead_find(m, url);
		status = module_ahead_wait(m, &ahead, 1);
	}

	/* document.write is ignored in every module script, an inline one too, and in the microtasks it leaves; not in its load event. */
	own = window == m->page->window;
	if (own)
		m->page->ignore_writes++;
	window->ignore_writes++;
	mark = vm_pin_enter(m->page->heap);
	vm_pin_local(m->page->heap, &kept_realm);
	vm_pin_local(m->page->heap, &kept_target);
	vm_pin_local(m->page->heap, &evaluation);
	if (window->realm->managed)
		vm_keep(&kept_realm, window->realm);
	target = element != NULL ? element : (found != NULL ? found->element : NULL);
	if (target != NULL)
		vm_keep(&kept_target, target);
	if (status == 0) {
		if (blank) {
			status = ENOENT;
		} else {
			cover = vm_cover_task_begin(m->page->heap);
			status = js_module_graph_run_covered(cover, m->graph, url, &syntax, &evaluation);
			vm_cover_task_end(m->page->heap, cover);
		}
	}
	module_ahead_leave(m);
	m->loading_trusted = saved;

	/* A script that ran out of memory has run as far as it did: it is said, and the page goes on. */
	if (status == ENOMEM) {
		evaluation = VM_VALUE_UNDEFINED;
		status = bind_callback_status(window, status, url);
	}
	if (status != 0 && status != ENOMEM && !blank)
		module_report(m, url, status, &syntax);
	is_external = found != NULL ? found->external : (element != NULL);
	parsed_or_ran = status == 0 || status == VM_THROWN ||
	    (status == EINVAL && syntax.message[0] != '\0');
	if (is_external)
		event_type = parsed_or_ran ? "load" : "error";
	else
		event_type = parsed_or_ran ? NULL : "error";

	/*
	 * A root that waits has run for its element (a script's load does not wait for an await); its failure is
	 * reported when it comes, and the reaction is there before the microtasks run.
	 */
	if (status == 0 && evaluation != VM_VALUE_UNDEFINED)
		status = module_report_later(m, evaluation);

	/* The microtasks run before the script's element hears of it. */
	if (status != ENOMEM) {
		cover = vm_cover_task_begin(m->page->heap);
		status = bind_checkpoint_covered(cover, window);
		vm_cover_task_end(m->page->heap, cover);
	}
	window->ignore_writes--;
	if (own)
		m->page->ignore_writes--;

	/* An external module hears load when its graph fetched (even on syntax or runtime error), else error; an inline one hears only error when a dependency fetch failed. */
	if (status == 0 && event_type != NULL && target != NULL && !window->detached) {
		cover = vm_cover_task_begin(m->page->heap);
		status = bind_fire_event_covered(cover, window, &target->node, event_type, 0, &canceled);
		vm_cover_task_end(m->page->heap, cover);
		if (status != ENOMEM) {
			cover = vm_cover_task_begin(m->page->heap);
			status = bind_checkpoint_covered(cover, window);
			vm_cover_task_end(m->page->heap, cover);
		}
	}
	vm_pin_leave(m->page->heap, mark);
	if (found != NULL && found->dynamic && found->element != NULL) {
		vm_heap_remove_root(m->page->heap, (struct vm_cell **)&found->element);
		found->element = NULL;
	}

	/* The graph may go with its frame from here on. */
	m->busy--;
	return status;
}

/*
 * Starts the load of a module for import(), through the calling window's
 * graph, and gives a promise of its namespace.  The module and what it
 * imports are fetched side by side; a task of its own runs it once they all
 * came, and settles the promise (a worker runs it at the call, or in a task of
 * its own when the call is made while the graph evaluates a module).  The
 * specifier is resolved against the base URL now, and source_flags are those
 * of the script that called import().  Throws when the specifier names no
 * module or the window is gone.
 */
int
page_import_module(
	void *context,
	struct bind_window *window,
	const char *specifier,
	const char *base,
	int json,
	unsigned source_flags,
	vm_value *promise)
{
	int status;

	/* A script's import() is never a worklet's addModule(). */
	status = module_import_call(context, window, specifier, base, json, source_flags, 0, promise);
	return status;
}

/*
 * The addModule() of an audio worklet's scope: import() of the module at url, whose root and imports are fetched with
 * credentials (a BIND_CREDENTIALS_*).  The promise resolves with 0 when the module ran (even when it threw, which the
 * scope's console is told) and with 1 when it could not be fetched, and rejects with what parsing or linking threw.
 */
int
page_import_worklet(
	void *context,
	struct bind_window *window,
	const char *url,
	int credentials,
	vm_value *promise)
{
	struct page_modules *m;
	struct page *page;
	int status;

	page = context;
	*promise = VM_VALUE_UNDEFINED;

	/* What the module imports is fetched as the call says. */
	status = page_modules_of(page, window, 1, &m);
	if (status != 0)
		return status;
	m->import_credentials = credentials;

	/* The URL is absolute, and names itself. */
	status = module_import_call(page, window, url, url, 0, 0, 1, promise);
	return status;
}

/* Starts import() (or an audio worklet's addModule(), with worklet) of the module specifier names against base. */
static int
module_import_call(
	struct page *page,
	struct bind_window *window,
	const char *specifier,
	const char *base,
	int json,
	unsigned source_flags,
	int worklet,
	vm_value *promise)
{
	struct page_import *import;
	struct page_modules *m;
	struct wb_buffer key;
	vm_value kept;
	size_t index;
	size_t mark;
	int evaluating;
	int waits;
	int status;

	*promise = VM_VALUE_UNDEFINED;

	/* A removed frame imports nothing, whether or not its module state is still kept. */
	if (window != NULL && window != page->window && window->detached)
		return vm_throw_error(window->realm, VM_ERROR_TYPE, "Failed to fetch dynamically imported module");
	status = page_modules_of(page, window, 1, &m);
	if (status == ENOENT)
		return vm_throw_error(window != NULL ? window->realm : page->realm, VM_ERROR_TYPE, "Failed to fetch dynamically imported module");
	if (status != 0)
		return status;
	status = module_graph_ensure(m);
	if (status != 0)
		return status;

	/* The graph names a module as a static import's does: a local file by its path. */
	wb_buffer_init(&key);
	status = module_resolve_text(m, base, specifier, &key);
	if (status != 0) {
		wb_buffer_release(&key);
		return status;
	}

	/* A document whose sandbox (its own or inherited) lacks allow-scripts loads none: import()'s promise is this one, which never settles. */
	if ((modules_window(m)->sandbox & BIND_SANDBOX_SCRIPTS) != 0) {
		wb_buffer_release(&key);
		return vm_promise_new(modules_realm(m), NULL, promise);
	}

	/* The call waits in the list, its promise pinned there. */
	status = import_task_ensure(m);
	if (status != 0) {
		wb_buffer_release(&key);
		return status;
	}
	import = calloc(1, sizeof(*import));
	if (import == NULL) {
		wb_buffer_release(&key);
		return ENOMEM;
	}
	import->promise = VM_VALUE_UNDEFINED;
	import->json = json;
	import->worklet = worklet;

	/* import() is trusted as the script that called it is: it was let in by a nonce or 'strict-dynamic'. */
	import->trusted = (source_flags & VM_SOURCE_CSP_TRUSTED) != 0U;
	import->key = strdup(wb_buffer_string(&key));
	wb_buffer_release(&key);
	status = import->key != NULL ? 0 : ENOMEM;
	if (status == 0)
		status = vm_promise_new(modules_realm(m), NULL, promise);
	if (status == 0) {
		import->promise = *promise;
		status = vm_pin_global(page->heap, &import->promise);
		if (status != 0)
			import->promise = VM_VALUE_UNDEFINED;
	}
	if (status == 0)
		status = wb_vector_push(&m->imports, &import);
	if (status != 0) {
		import_free(m, import);
		return status;
	}

	/* What the module imports is fetched ahead too, a JSON module as any other. */
	m->ahead_users++;
	status = module_ahead_start(m, import->key, json, import->trusted, 0, NULL, &import->ahead);
	waits = module_waits(modules_window(m));
	if (status == 0 && waits)
		status = module_ahead_wait(m, &import->ahead, 1);

	/* The entry's place in the list, which a failure or the run takes it from. */
	for (index = 0; index < m->imports.count; index++) {
		if (*(struct page_import **)wb_vector_at(&m->imports, index) == import)
			break;
	}
	if (status != 0) {
		module_import_detach(m, index);
		module_ahead_leave(m);
		import_free(m, import);
		return status;
	}

	/* A window or a worklet takes what already came; the promise is read again from the pinned slot, as what ran since may have moved it. */
	if (!waits) {
		(void)module_ahead_run(m);
		*promise = import->promise;
		return 0;
	}

	/* An evaluation cannot run inside another one: a worker that calls import() while a module runs has a task run it. */
	evaluating = js_module_graph_evaluating(m->graph);
	if (evaluating) {
		import->ready = 1;
		status = bind_timer_start(modules_realm(m), m->import_task, 0.0, BIND_TIMER_OWN);
		if (status != 0) {
			module_import_detach(m, index);
			module_ahead_leave(m);
			import_free(m, import);
			return status;
		}
		*promise = import->promise;
		return 0;
	}

	/* A worker runs it here; the run frees the entry. */
	mark = vm_pin_enter(page->heap);
	vm_pin_local(page->heap, &kept);
	kept = import->promise;
	status = module_import_run(m, index);
	*promise = kept;
	vm_pin_leave(page->heap, mark);
	return status;
}

/* Frees a waiting call of import(), letting its promise go (the table's use of it is ended by the caller). */
static void
import_free(
	struct page_modules *m,
	struct page_import *import)
{
	if (import->promise != VM_VALUE_UNDEFINED)
		vm_unpin_global(m->page->heap, &import->promise);
	free(import->key);
	free(import);
}

/* Makes the function a timer calls to run a ready import(), once. */
static int
import_task_ensure(
	struct page_modules *m)
{
	struct vm_function *function;
	int status;

	if (m->import_task != VM_VALUE_UNDEFINED)
		return 0;
	status = js_builtin_function(modules_realm(m), "", 0, module_import_task, NULL, &function);
	if (status != 0)
		return status;

	/* Pinned before anything can collect. */
	m->import_task = vm_value_cell(function);
	status = vm_pin_global(m->page->heap, &m->import_task);
	if (status != 0) {
		m->import_task = VM_VALUE_UNDEFINED;
		return status;
	}
	return 0;
}

/* Takes the entry at a place off the list of waiting import() calls, the others keeping their order. */
static void
module_import_detach(
	struct page_modules *m,
	size_t index)
{
	struct page_import **entries;

	entries = m->imports.items;
	memmove(&entries[index], &entries[index + 1U], (m->imports.count - index - 1U) * sizeof(*entries));
	m->imports.count--;
}

/* Throws what import() rejects with for a module that does not load. */
static int
module_import_error(
	struct page_modules *m,
	int status,
	const struct js_syntax_error *syntax,
	const char *key)
{
	struct wb_buffer url;
	struct wb_buffer message;
	const char *named;
	int absolute;
	int error;

	/* A text that does not parse is a SyntaxError of its own. */
	if (status == EINVAL && syntax->message[0] != '\0')
		return vm_throw_error(modules_realm(m), syntax->too_deep ? VM_ERROR_RANGE : VM_ERROR_SYNTAX, syntax->message);

	/* A local file's path is named by its file: URL. */
	wb_buffer_init(&url);
	wb_buffer_init(&message);
	named = key;
	error = 0;
	absolute = wb_os_path_is_absolute(key);
	if (absolute) {
		error = net_url_from_file_path(key, &url);
		if (error == 0)
			named = wb_buffer_string(&url);
	}

	/* Anything else is a TypeError that says which module. */
	if (error == 0)
		error = wb_buffer_printf(&message, "Failed to fetch dynamically imported module: %s", named);
	if (error == 0)
		error = vm_throw_error(modules_realm(m), VM_ERROR_TYPE, wb_buffer_string(&message));
	wb_buffer_release(&message);
	wb_buffer_release(&url);
	return error;
}

/*
 * Tells whether a window's import() waits for what it loads: a dedicated worker's does, on its own thread.  A page's
 * and an audio worklet's (whose thread computes sound) run it in a task once all of it came.
 */
static int
module_waits(
	const struct bind_window *window)
{
	return window->worker && !window->worklet;
}

/*
 * Settles the promise of an audio worklet's addModule() (page_import_worklet) after its graph was run with status.
 * Returns what import() does: VM_THROWN when the promise is to reject with what was thrown.
 */
static int
module_import_worklet_settle(
	struct page_modules *m,
	struct page_import *import,
	int status,
	const struct js_syntax_error *syntax,
	vm_value evaluation)
{
	struct vm_realm *realm;
	vm_value reason;
	size_t mark;
	int parsed;
	int linked;

	realm = modules_realm(m);

	/* A failure that ends the scope. */
	if (status == ENOMEM || status == VM_TERMINATED)
		return status;

	/* A script that threw ran: its exception is the scope's to tell. */
	if (status == VM_THROWN) {
		linked = js_module_graph_linked(m->graph, import->key);
		if (!linked)
			return status;
		mark = vm_pin_enter(realm->heap);
		vm_pin_local(realm->heap, &reason);
		reason = realm->exception;
		realm->exception = VM_VALUE_UNDEFINED;
		bind_report_exception(modules_window(m), reason);
		status = vm_promise_resolve(realm, import->promise, vm_value_int32(0));
		return vm_pin_return(realm->heap, mark, status);
	}

	/* A text that did not parse rejects as import() does; anything else did not come. */
	if (status != 0) {
		parsed = status == EINVAL && syntax->message[0] != '\0';
		if (parsed) {
			status = module_import_error(m, status, syntax, import->key);
			return status;
		}
		status = vm_promise_resolve(realm, import->promise, vm_value_int32(1));
		return status;
	}

	/* A top-level await that stays is not waited for; its failure is told when it comes. */
	if (evaluation != VM_VALUE_UNDEFINED) {
		status = module_report_later(m, evaluation);
		if (status != 0)
			return status;
	}
	status = vm_promise_resolve(realm, import->promise, vm_value_int32(0));
	return status;
}

/*
 * Runs the module of one waiting call of import() and settles its promise.
 * The entry is taken off the list first, as the module's script may add calls
 * and run others.  Only ENOMEM or VM_TERMINATED leaves the promise unsettled.
 */
static int
module_import_run(
	struct page_modules *m,
	size_t index)
{
	struct page_import *import;
	struct page_import *other;
	struct js_syntax_error syntax;
	struct vm_realm *realm;
	struct vm_heap *heap;
	vm_value kept_realm;
	vm_value namespace_object;
	vm_value evaluation;
	vm_value reason;
	size_t rest;
	size_t mark;
	int saved;
	int status;

	import = *(struct page_import **)wb_vector_at(&m->imports, index);
	module_import_detach(m, index);
	realm = modules_realm(m);
	heap = m->page->heap;

	/* The graph is not released while a script it runs removes its own frame. */
	m->busy++;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &namespace_object);
	vm_pin_local(heap, &evaluation);
	vm_pin_local(heap, &reason);
	vm_pin_local(heap, &kept_realm);
	if (realm->managed)
		vm_keep(&kept_realm, realm);

	/* A module another call failed to load in the same run of the table is not asked for again. */
	memset(&syntax, 0, sizeof(syntax));
	if (import->failed != 0) {
		status = import->failed;
		syntax = import->syntax;
	} else {
		saved = m->loading_trusted;
		m->loading_trusted = import->trusted;
		status = js_module_graph_import(m->graph, import->key, import->json, &syntax, &namespace_object, &evaluation);
		m->loading_trusted = saved;
		if (status != 0 && status != VM_THROWN && status != ENOMEM && status != VM_TERMINATED) {
			for (rest = 0; rest < m->imports.count; rest++) {
				other = *(struct page_import **)wb_vector_at(&m->imports, rest);
				if (!other->ready || other->json != import->json || strcmp(other->key, import->key) != 0)
					continue;
				other->failed = status;
				other->syntax = syntax;
			}
		}
	}

	/* The namespace resolves the promise, once the evaluation has ended when it waits; a failure rejects it with what was thrown. */
	if (import->worklet)
		status = module_import_worklet_settle(m, import, status, &syntax, evaluation);
	else if (status == 0 && evaluation == VM_VALUE_UNDEFINED)
		status = vm_promise_resolve(realm, import->promise, namespace_object);
	else if (status == 0)
		status = module_import_wait(m, evaluation, namespace_object, import->promise);
	else if (status != VM_THROWN && status != ENOMEM && status != VM_TERMINATED)
		status = module_import_error(m, status, &syntax, import->key);
	if (status == VM_THROWN) {
		reason = realm->exception;
		realm->exception = VM_VALUE_UNDEFINED;
		status = vm_promise_reject(realm, import->promise, reason);
	}
	vm_pin_leave(heap, mark);
	import_free(m, import);
	module_ahead_leave(m);

	/* The next one ready has a task of its own. */
	module_imports_check(m);

	/* The graph may go with its frame from here on. */
	m->busy--;
	return status;
}

/*
 * Settles the promise of an import() when the evaluation it waits for does:
 * with the module's namespace when that is fulfilled, and with its reason
 * when it is rejected.
 */
static int
module_import_wait(
	struct page_modules *m,
	vm_value evaluation,
	vm_value namespace_object,
	vm_value promise)
{
	struct vm_function *function;
	struct vm_realm *realm;
	vm_value fulfilled;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	realm = modules_realm(m);
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &evaluation);
	vm_pin_argument(realm->heap, &namespace_object);
	vm_pin_argument(realm->heap, &promise);
	vm_pin_local(realm->heap, &fulfilled);

	/* The function that gives the namespace, which it holds. */
	status = js_builtin_function(realm, "", 1, module_import_namespace, NULL, &function);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	function->data = namespace_object;
	vm_heap_barrier_value(realm->heap, &function->object.cell, namespace_object);
	fulfilled = vm_value_cell(function);

	/* The promise follows the evaluation: what the function gives, or the reason it was rejected with. */
	status = vm_promise_then(realm, evaluation, fulfilled, VM_VALUE_UNDEFINED, promise, VM_VALUE_EMPTY, VM_VALUE_EMPTY);

	/* Succeeded or not, the slots are given back. */
	return vm_pin_return(realm->heap, mark, status);
}

/* The reaction of an import()'s evaluation that was fulfilled: the namespace it holds. */
static int
module_import_namespace(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Succeeded: the namespace. */
	*result = js_builtin_callee(realm)->data;
	return 0;
}

/* The task of a window's ready import(): runs the first of them, the microtasks running after it as after any timer. */
static int
module_import_task(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct page_import *import;
	struct bind_window *window;
	struct page_modules *m;
	size_t index;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	status = page_modules_of(window->host.context, window, 0, &m);
	if (status == ENOENT)
		return 0;
	if (status != 0)
		return status;
	m->import_queued = 0;
	for (index = 0; index < m->imports.count; index++) {
		import = *(struct page_import **)wb_vector_at(&m->imports, index);
		if (import->ready)
			return module_import_run(m, index);
	}
	return 0;
}

/* Marks the waiting calls of import() whose modules all came, and sets the task that runs one of them. */
static void
module_imports_check(
	struct page_modules *m)
{
	const struct bind_window *window;
	struct page_import *import;
	size_t index;
	int result;
	int ready;
	int waits;
	int status;

	if (m->imports.count == 0)
		return;

	/* A removed frame runs none; a worker runs its import() at the call. */
	window = modules_window(m);
	waits = module_waits(window);
	if (window->detached || waits)
		return;
	ready = 0;
	for (index = 0; index < m->imports.count; index++) {
		import = *(struct page_import **)wb_vector_at(&m->imports, index);
		if (!import->ready) {
			/* A walk of its own for each: a walk meets an entry once, so a shared one would take a module two calls reach for one come. */
			m->ahead_scan++;
			result = module_ahead_scan(m, import->ahead, NULL);
			import->ready = result != AHEAD_WAIT;
		}
		if (import->ready)
			ready = 1;
	}
	if (!ready || m->import_queued)
		return;

	/* Without memory the next check tries again. */
	status = bind_timer_start(modules_realm(m), m->import_task, 0.0, BIND_TIMER_OWN);
	if (status == 0)
		m->import_queued = 1;
}

/* Tells whether a module state has a call of import() that has not run (with coming_only, one whose modules are on their way). */
static int
module_imports_any(
	const struct page_modules *m,
	int coming_only)
{
	const struct page_import *import;
	const struct bind_window *window;
	size_t index;

	if (m->imports.count == 0)
		return 0;
	window = modules_window(m);
	if (window->detached)
		return 0;
	for (index = 0; index < m->imports.count; index++) {
		import = *(struct page_import *const *)wb_vector_at(&m->imports, index);
		if (!coming_only || !import->ready)
			return 1;
	}
	return 0;
}

/* Tells whether an import() of the page's windows has yet to run; with coming_only set, whether what one loads is still on its way. */
int
page_modules_importing(
	const struct page *page,
	int coming_only)
{
	const struct page_modules *m;
	size_t index;
	int found;

	found = module_imports_any(&page->modules, coming_only);
	for (index = 0; !found && index < page->frame_modules.count; index++) {
		m = *(struct page_modules *const *)wb_vector_at(&page->frame_modules, index);
		found = module_imports_any(m, coming_only);
	}
	return found;
}

/*
 * Resolves a dependency against its owning module, under the window's import
 * maps: a specifier that starts with "/", "./" or "../" is relative to the
 * module, any other must be an absolute URL or be named by a map.  One that
 * names no URL throws a TypeError.
 */
static int
module_resolve(
	void *context,
	const char *base,
	const uint16_t *specifier,
	size_t length,
	struct wb_buffer *url)
{
	struct wb_buffer href;
	int status;

	wb_buffer_init(&href);
	status = wb_units_to_utf8(specifier, length, &href);
	if (status == 0)
		status = module_resolve_text(context, base, wb_buffer_string(&href), url);
	wb_buffer_release(&href);
	return status;
}

/* Resolves a specifier (UTF-8) as module_resolve does; one that names no URL throws a TypeError. */
static int
module_resolve_text(
	struct page_modules *m,
	const char *base,
	const char *href,
	struct wb_buffer *url)
{
	struct wb_buffer message;
	const char *why;
	int status;

	status = module_resolve_url(m, base, href, url, &why);
	if (status != 0 && status != ENOMEM) {
		wb_buffer_init(&message);
		status = wb_buffer_printf(&message, "Failed to resolve module specifier \"%s\"", href);
		if (status == 0 && why != NULL)
			status = wb_buffer_printf(&message, ": %s", why);
		if (status == 0)
			status = vm_throw_error(modules_realm(m), VM_ERROR_TYPE, wb_buffer_string(&message));
		wb_buffer_release(&message);
	}
	return status;
}

/*
 * Resolves a specifier (UTF-8) against the name of a module as module_resolve_text
 * does, and throws nothing: an errno value (not ENOMEM) says it names no URL.
 * The URL is written as the graph names modules (a local file's by its path).
 */
static int
module_resolve_url(
	struct page_modules *m,
	const char *base,
	const char *href,
	struct wb_buffer *url,
	const char **why)
{
	struct wb_buffer serialized;
	struct wb_buffer drive;
	const char *specifier;
	int relative;
	int absolute;
	int local;
	int status;

	/* A drive's path names that file of a local page, as page_resolve_location reads it. */
	*why = NULL;
	base = module_base_of(m, base);
	wb_buffer_init(&serialized);
	wb_buffer_init(&drive);
	specifier = href;
	status = 0;
	relative = module_specifier_relative(href);
	absolute = wb_os_path_is_absolute(href);
	local = wb_os_path_is_absolute(base);
	if (!local)
		local = strncmp(base, "file:", 5U) == 0;
	if (!relative && absolute && local) {
		status = net_url_from_file_path(href, &drive);
		specifier = wb_buffer_string(&drive);
	}

	/* The specifier under the maps, then as the graph names modules. */
	if (status == 0)
		status = page_import_map_resolve(m, base, specifier, &serialized, why);
	if (status == 0)
		status = page_resolve_location(wb_buffer_string(&serialized), wb_buffer_string(&serialized), url);
	wb_buffer_release(&drive);
	wb_buffer_release(&serialized);
	if (status != 0)
		return status;

	/* Succeeded: the name is written. */
	return 0;
}

/* Tells the base URL of the module the graph names url: an inline root's is the document's, a redirected one's the URL its response came from, any other's its name. */
static const char *
module_base_of(
	const struct page_modules *m,
	const char *url)
{
	const struct page_inline_module *entry;
	const struct page_module_arrival *arrival;
	size_t index;
	int differs;

	/* An inline root. */
	for (index = 0; index < m->scripts.count; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		if (!entry->external && entry->base != NULL && strcmp(entry->url, url) == 0)
			return entry->base;
	}

	/* One a redirect led elsewhere. */
	for (index = 0; index < m->arrivals.count; index++) {
		arrival = wb_vector_at(&m->arrivals, index);
		differs = strcmp(arrival->url, url);
		if (differs == 0)
			return arrival->base;
	}

	/* Succeeded: any other module is at its name. */
	return url;
}

/* Supplies an inline root or fetches an HTTP JavaScript dependency. */
static int
module_fetch(
	void *context,
	const char *url,
	struct wb_units *source)
{
	struct page_inline_module *entry;
	struct net_response response;
	struct page_modules *m;
	const unsigned char *bytes;
	size_t length;
	size_t index;
	int status;

	m = context;
	for (index = 0; index < m->scripts.count; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		if (!entry->external && strcmp(entry->url, url) == 0)
			return wb_units_append(source, entry->source.data, entry->source.length);
	}
	status = module_fetch_checked(m, url, &response);
	if (status != 0)
		return status;
	bytes = response.body.data;
	length = response.body.length;
	if (length >= 3 && bytes[0] == 0xefU && bytes[1] == 0xbbU && bytes[2] == 0xbfU) {
		bytes += 3;
		length -= 3;
	}
	status = wb_utf8_to_units(bytes, length, source);
	net_response_release(&response);
	return status;
}

/*
 * Fetches an HTTP JavaScript dependency and judges it: a policy that does not let it in or where its redirects go
 * (which it tells of), a status other than 2xx, a type that is not JavaScript, and an integrity that does not match are EINVAL.  The response is the caller's
 * when this returns 0.
 */
static int
module_fetch_checked(
	struct page_modules *m,
	const char *url,
	struct net_response *response)
{
	struct page_inline_module *entry;
	struct dom_element *element;
	struct wb_buffer rules;
	size_t index;
	int refused;
	int judged;
	int status;
	int usable;
	int root;

	/* Whether an element named the URL. */
	root = 0;
	element = NULL;
	for (index = 0; index < m->scripts.count; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		if (entry->external && strcmp(entry->url, url) == 0) {
			root = 1;
			element = entry->element;
			break;
		}
	}

	/* A module no element named is checked unless the script that loads it was let in by a nonce or 'strict-dynamic', which trusts what it imports. */
	if (!m->loading_trusted && !root) {
		status = module_csp_check(m, NULL, url, NULL, NULL);
		if (status == EACCES)
			return EINVAL;
		if (status != 0)
			return status;
	}

	/* Its fetch, whose redirects are asked of the policies. */
	wb_buffer_init(&rules);
	status = module_hop_rules(m, url, m->loading_trusted, &rules);
	if (status == 0)
		status = module_fetch_response(m, url, wb_buffer_string(&rules), response);

	/* A redirect the policies do not allow is told of, and refused as their refusal of its URL is. */
	refused = 0;
	judged = 0;
	if ((status == 0 || status == EPERM) && !m->loading_worker && (root || !m->loading_trusted) && net_loader_takes(url) && response->url.length != 0)
		judged = bind_csp_script_redirected(modules_window(m), element, wb_buffer_string(&rules), url, wb_buffer_string(&response->url), &refused);
	wb_buffer_release(&rules);
	if (judged != 0) {
		net_response_release(response);
		return judged;
	}
	if (status == EPERM || refused) {
		net_response_release(response);
		return EINVAL;
	}
	if (status != 0)
		return status;
	status = module_redirect_check(m, url, response);
	if (status != 0) {
		net_response_release(response);
		return status;
	}

	/* Only a successful response of a JavaScript type whose bytes match the integrity metadata is a module. */
	usable = 0;
	if (response->status >= 200 && response->status <= 299)
		usable = module_javascript_mime(&response->content_type);
	if (usable)
		usable = module_integrity_ok(m, url, response->body.data, response->body.length);
	if (!usable) {
		net_response_release(response);
		return EINVAL;
	}

	/* What it imports is resolved against where its response came from. */
	status = module_arrival_note(m, url, wb_buffer_string(&response->url));
	if (status != 0) {
		net_response_release(response);
		return status;
	}

	/* Succeeded: the response is the caller's. */
	return 0;
}

/*
 * Tells whether the bytes fetched from a URL match its integrity metadata: that of the integrity attributes of the
 * roots that name it, or, when none has the attribute (an empty one is one), that of the import maps.
 */
static int
module_integrity_ok(
	const struct page_modules *m,
	const char *url,
	const unsigned char *bytes,
	size_t length)
{
	const struct page_inline_module *entry;
	size_t index;
	int attributed;
	int matches;

	/* Every attribute of a root that names the URL must match. */
	attributed = 0;
	for (index = 0; index < m->scripts.count; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		if (!entry->external || entry->integrity == NULL || strcmp(entry->url, url) != 0)
			continue;
		attributed = 1;
		matches = wb_integrity_matches(entry->integrity, bytes, length);
		if (!matches)
			return 0;
	}
	if (attributed)
		return 1;

	/* A module with no attribute of its own has what the maps say of its URL. */
	matches = page_import_map_integrity_ok(m->import_map, url, bytes, length);
	return matches;
}

/*
 * Tells what a module's fetch takes from the root that led to it: whether it is made with credentials
 * (crossorigin="use-credentials"), and its referrer policy (a NET_REFERRER_*, or 0 for the document's) in *referrer_policy
 * unless that is NULL.  from is the entry that imports it, or NULL for a root or a module already in the table.
 */
static int
module_root_options(
	const struct page_modules *m,
	const char *url,
	const struct page_module_ahead *from,
	int *referrer_policy)
{
	const struct page_inline_module *entry;
	size_t index;

	/* An import is fetched as the module that imports it. */
	if (referrer_policy != NULL)
		*referrer_policy = 0;
	if (from == NULL)
		from = module_ahead_find(m, url);
	if (from != NULL) {
		if (referrer_policy != NULL)
			*referrer_policy = from->referrer_policy;
		return from->credentials;
	}

	/* A worker whose script asked for them sends them with every import. */
	if (m->import_credentials == BIND_CREDENTIALS_INCLUDE)
		return 1;

	/* A root asks for itself. */
	for (index = 0; index < m->scripts.count; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		if (entry->external && strcmp(entry->url, url) == 0) {
			if (referrer_policy != NULL)
				*referrer_policy = entry->referrer_policy;
			return entry->credentials;
		}
	}
	return 0;
}

/* Writes what the redirects of a module's fetch are asked of: a root's own rules, none for what a trusted script imports, else an import's. */
static int
module_hop_rules(
	struct page_modules *m,
	const char *url,
	int trusted,
	struct wb_buffer *out)
{
	const struct page_inline_module *entry;
	size_t index;
	int status;

	/* A root keeps the rules of the time its element named it. */
	for (index = 0; index < m->scripts.count; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		if (!entry->external || strcmp(entry->url, url) != 0)
			continue;
		if (entry->rules == NULL)
			return 0;
		status = wb_buffer_append_string(out, entry->rules);
		return status;
	}

	/* What a script let in by a nonce or 'strict-dynamic' imports is not looked at by its host. */
	if (trusted)
		return 0;

	/* The redirects of a worker's static import are held to worker-src, another's to script-src. */
	if (m->loading_worker)
		status = bind_csp_hop_rules(modules_window(m), BIND_CSP_WORKER, out);
	else
		status = bind_csp_script_rules(modules_window(m), NULL, out);
	return status;
}

/* Serializes the origin a module's request is made from (the frame's own when it names one, else the page's), and whether that origin owns the URL. */
static int
module_request_origin(
	struct page_modules *m,
	const char *url,
	struct wb_buffer *origin,
	int *own)
{
	int given;
	int status;

	given = 0;
	if (m->window != NULL) {
		status = bind_window_request_origin(m->window, origin, &given);
		if (status != 0)
			return status;
	}
	if (given)
		*own = strncmp(url, "data:", 5U) == 0 || page_origin_owns(wb_buffer_string(origin), url);
	else
		*own = page_url_own_origin(m->page, url);
	return given ? 0 : page_origin_text(m->page, origin);
}

/*
 * Keeps where the response of the module the graph names url came from, for
 * module_base_of, when a redirect led it to another URL.  The last response
 * read for the URL is the one that counts: the URL of a module that failed is
 * asked for again.  Returns 0 or ENOMEM.
 */
static int
module_arrival_note(
	struct page_modules *m,
	const char *url,
	const char *final_url)
{
	struct page_module_arrival arrival;
	int same;
	int status;

	/* What an earlier response of the URL said no longer holds. */
	module_arrival_forget(m, url);

	/* A module whose response came from its name, or from no URL, is at its name. */
	status = module_url_same(final_url, url, &same);
	if (status != 0)
		return status;
	if (same || final_url[0] == '\0')
		return 0;

	/* Copies the name. */
	arrival.url = strdup(url);
	if (arrival.url == NULL)
		return ENOMEM;

	/* Copies the URL the response came from. */
	arrival.base = strdup(final_url);
	if (arrival.base == NULL) {
		free(arrival.url);
		return ENOMEM;
	}

	/* The table owns the two copies from here on. */
	status = wb_vector_push(&m->arrivals, &arrival);
	if (status != 0) {
		free(arrival.url);
		free(arrival.base);
		return status;
	}

	/* Succeeded: the base is kept. */
	return 0;
}

/* Takes what is kept of where the response of a URL came from out of the table. */
static void
module_arrival_forget(
	struct page_modules *m,
	const char *url)
{
	struct page_module_arrival *arrival;
	struct page_module_arrival *last;
	size_t index;
	int differs;

	/* Looks for the one entry a URL may have. */
	for (index = 0; index < m->arrivals.count; index++) {
		arrival = wb_vector_at(&m->arrivals, index);
		differs = strcmp(arrival->url, url);
		if (differs != 0)
			continue;

		/* The last entry takes its place. */
		free(arrival->url);
		free(arrival->base);
		last = wb_vector_at(&m->arrivals, m->arrivals.count - 1U);
		*arrival = *last;
		m->arrivals.count--;
		return;
	}
}

/* Tells whether the URL a response came from, written as a module's URL is, is the URL asked for. */
static int
module_url_same(
	const char *final_url,
	const char *url,
	int *same)
{
	struct wb_buffer final;
	int status;

	*same = strcmp(final_url, url) == 0;
	if (*same || final_url[0] == '\0')
		return 0;
	wb_buffer_init(&final);
	status = page_resolve_location(final_url, final_url, &final);
	if (status == 0)
		*same = strcmp(wb_buffer_string(&final), url) == 0;
	else if (status != ENOMEM)
		status = 0;
	wb_buffer_release(&final);
	return status;
}

/* Makes a module's URL a string: a local file's path is written as its file: URL. */
static struct vm_string *
module_url_string(
	struct vm_heap *heap,
	const char *url)
{
	struct vm_string *text;
	struct wb_buffer from_path;

	if (!wb_os_path_is_absolute(url))
		return vm_string_fixed_utf8(heap, url, strlen(url));
	wb_buffer_init(&from_path);
	text = NULL;
	if (net_url_from_file_path(url, &from_path) == 0)
		text = vm_string_fixed_utf8(heap, wb_buffer_string(&from_path), from_path.length);
	wb_buffer_release(&from_path);
	return text;
}

/* Fetches the text of a JSON module: a response with a JSON type that connect-src allows, the page may read, and whose bytes match the integrity given for its URL. */
static int
module_fetch_json(
	void *context,
	const char *url,
	struct wb_units *source)
{
	struct net_response response;
	struct page_modules *m;
	struct bind_window *window;
	struct wb_buffer rules;
	const unsigned char *bytes;
	size_t length;
	int reached;
	int status;

	/* A JSON module is a fetch that connect-src governs: its URL is asked first, and its redirects as they come. */
	m = context;
	status = module_json_policy(m, url, NULL);
	if (status != 0)
		return status;
	window = modules_window(m);
	wb_buffer_init(&rules);
	if (window != NULL)
		status = bind_csp_hop_rules(window, BIND_CSP_CONNECT, &rules);

	/* A successful response of a JSON type, read as a module is. */
	if (status == 0)
		status = module_fetch_response(m, url, wb_buffer_string(&rules), &response);
	wb_buffer_release(&rules);

	/* A redirect is told of where it reached, and refused when a policy that enforces does not allow it. */
	reached = 0;
	if ((status == 0 || status == EPERM) && net_loader_takes(url) && response.url.length != 0)
		reached = module_json_policy(m, url, wb_buffer_string(&response.url));
	if (status == EPERM || reached != 0) {
		net_response_release(&response);
		return reached != 0 ? reached : EINVAL;
	}
	if (status != 0)
		return status;
	status = module_redirect_check(m, url, &response);
	if (status != 0) {
		net_response_release(&response);
		return status;
	}
	if (response.status < 200 || response.status > 299 || !module_json_mime(&response.content_type) ||
	    !module_integrity_ok(m, url, response.body.data, response.body.length)) {
		net_response_release(&response);
		return EINVAL;
	}

	/* Its text, without a byte order mark. */
	bytes = response.body.data;
	length = response.body.length;
	if (length >= 3 && bytes[0] == 0xefU && bytes[1] == 0xbbU && bytes[2] == 0xbfU) {
		bytes += 3;
		length -= 3;
	}
	status = wb_utf8_to_units(bytes, length, source);
	net_response_release(&response);
	return status;
}

/* Recognizes a JSON MIME type: application/json, text/json, or any type that ends in +json; both its parts have to be tokens. */
static int
module_json_mime(
	const struct wb_buffer *type)
{
	const unsigned char *bytes;
	size_t start;
	size_t end;
	size_t index;
	size_t slash;
	unsigned char unit;
	char lower[64];

	/* The essence, without parameters. */
	bytes = type->data;
	start = 0;
	while (start < type->length && (bytes[start] == ' ' || bytes[start] == '\t'))
		start++;
	end = start;
	while (end < type->length && bytes[end] != ';')
		end++;
	while (end > start && (bytes[end - 1] == ' ' || bytes[end - 1] == '\t'))
		end--;
	if (end - start >= sizeof(lower))
		return 0;

	/* Lowers it; a byte that no token holds, or a second slash, makes it no type. */
	slash = 0;
	for (index = 0; index < end - start; index++) {
		unit = bytes[start + index];
		if (unit >= 'A' && unit <= 'Z')
			unit = (unsigned char)(unit + 0x20U);
		if (unit == '/' && slash == 0 && index != 0)
			slash = index;
		else if ((unit < 'a' || unit > 'z') && (unit < '0' || unit > '9') && (unit == '\0' || strchr("!#$%&'*+-.^_`|~", unit) == NULL))
			return 0;
		lower[index] = (char)unit;
	}
	lower[end - start] = '\0';

	/* Without a type and a subtype it is none. */
	if (slash == 0 || slash + 1U == end - start)
		return 0;

	/* The two names of JSON, or its suffix. */
	if (strcmp(lower, "application/json") == 0 || strcmp(lower, "text/json") == 0)
		return 1;
	if (end - start > 5U && strcmp(lower + (end - start) - 5U, "+json") == 0)
		return 1;
	return 0;
}

/*
 * Fetches a module's URL as a module script is fetched (the CORS mode): the
 * page's own data: URL and object URL are read as they are; any other is
 * asked for with the page's Origin, another origin's without the page's
 * cookies unless its root asked for credentials, and must allow the page's
 * origin to read it.  Each redirect is asked of rules (NULL or empty:
 * none); a refused one is EPERM, and the response holds the URL it was going
 * to.  Returns 0 or an errno value (EACCES: not allowed).
 */
static int
module_fetch_response(
	struct page_modules *m,
	const char *url,
	const char *rules,
	struct net_response *response)
{
	struct page *page;
	struct wb_buffer origin;
	struct wb_buffer source;
	struct wb_buffer header;
	struct net_send send;
	int credentials;
	int referrer_policy;
	int own;
	int status;

	/* An object URL's Blob, and the page's own origin (or the frame's, when its requests are not the page's). */
	page = m->page;
	net_response_init(response);
	if (strncmp(url, "blob:", 5U) == 0)
		return module_fetch_blob(m, url, response);
	wb_buffer_init(&origin);
	status = module_request_origin(m, url, &origin, &own);
	if (status != 0) {
		wb_buffer_release(&origin);
		return status;
	}

	/* The credentials its root asked for; what the page fetched for the graph ahead of it, then what the view fetched ahead, as this request. */
	credentials = module_root_options(m, url, NULL, &referrer_policy);
	status = module_ahead_take(m, url, own, wb_buffer_string(&origin), credentials, response);
	if (status == ENOENT && strncmp(url, "data:", 5U) != 0)
		status = module_fetch_ahead(m, url, wb_buffer_string(&origin), credentials, own, response);
	if (status != ENOENT) {
		wb_buffer_release(&origin);
		return status;
	}

	/* A data: URL or a local file is read as it is, with no cookie. */
	net_http_set_kind(NET_FETCH_SCRIPT);
	if (own && !net_loader_takes(url)) {
		wb_buffer_release(&origin);
		status = page_fetch_response(NULL, url, url, response);
		net_http_set_kind(NET_FETCH_DOCUMENT);
		return status;
	}

	/* Any other says which origin asks, its own too (a redirect may leave it), with the credentials its root asked for. */
	wb_buffer_init(&source);
	wb_buffer_init(&header);
	memset(&send, 0, sizeof(send));
	send.keep_kind = 1;
	status = page_referrer_send(page, m->window, &source, &send);
	if (referrer_policy != 0)
		send.referrer_policy = referrer_policy;
	if (status == 0)
		status = module_send_fill(m, url, wb_buffer_string(&origin), credentials, &header, &send);
	if (rules != NULL && rules[0] != '\0') {
		send.hop_check = bind_csp_hop_refused;
		send.hop_rules = rules;
	}
	if (status == 0)
		status = net_http_fetch_send(page_cookies(page), url, &send, response);
	net_http_set_kind(NET_FETCH_DOCUMENT);
	wb_buffer_release(&header);
	wb_buffer_release(&source);

	/* Another origin's response must let the request's origin (or "null" once tainted) read it. */
	if (status == 0 && !own &&
	    !page_cors_allows_origin(response->origin_tainted ? "null" : wb_buffer_string(&origin),
	        (const char *)response->headers.data, response->headers.length, credentials)) {
		net_response_release(response);
		net_response_init(response);
		status = module_refused(m, url, wb_buffer_string(&origin));
	}
	wb_buffer_release(&origin);
	return status;
}

/*
 * Fills what a module's request from origin (serialized) needs, its Origin
 * line kept in header: what a CORS script's does, then what the module script
 * of a worker says of the credentials of its imports, and, in a worker, that
 * the fetch is one of a worker's.  credentials is what the module's root asked
 * for.  Returns 0 or ENOMEM.
 */
static int
module_send_fill(
	struct page_modules *m,
	const char *url,
	const char *origin,
	int credentials,
	struct wb_buffer *header,
	struct net_send *send)
{
	const struct page_module_ahead *ahead;
	struct bind_window *window;
	int omit;
	int status;

	/* A CORS script's request. */
	status = page_script_cors_fill(origin, credentials ? PAGE_CORS_CREDENTIALS : PAGE_CORS_ANONYMOUS, url, header, send);
	if (status != 0)
		return status;

	/* A worker's script that asked for no cookie sends none anywhere; the call that led to the module says, as later calls may ask otherwise. */
	omit = m->import_credentials == BIND_CREDENTIALS_OMIT;
	ahead = module_ahead_find(m, url);
	if (ahead != NULL)
		omit = ahead->omit;
	if (omit)
		send->credentials = NET_CREDENTIALS_OMIT;

	/* A dedicated worker's requests say what they are for (Sec-Fetch-Dest: worker); an audio worklet's are not a worker's. */
	window = modules_window(m);
	if (window != NULL)
		send->worker = window->worker && !window->worklet;

	/* Succeeded: the request is filled. */
	return 0;
}

/*
 * Reads what the view fetched ahead as the request module_fetch_response would make (the CORS mode the module's root asked
 * for, from origin, serialized) into response.  ENOENT when nothing was; EACCES when another origin's response does not let
 * origin read it; else the error its fetch ended with, or 0.
 */
static int
module_fetch_ahead(
	struct page_modules *m,
	const char *url,
	const char *origin,
	int credentials,
	int own,
	struct net_response *response)
{
	const struct page_prefetched *ahead;
	struct page_prefetched *preload;

	/* One fetched in this mode from this origin (a module preload that came too), as it ended; a preload on its way is waited for. */
	ahead = page_prefetched_find_cors(m->page, url, credentials ? PAGE_CORS_CREDENTIALS : PAGE_CORS_ANONYMOUS, origin);
	if (ahead == NULL) {
		preload = page_preload_take(m->page, url, NET_FETCH_SCRIPT, credentials ? PAGE_CORS_CREDENTIALS : PAGE_CORS_ANONYMOUS, origin, 1);
		if (preload != NULL && preload->pending) {
			if (module_preload_wait(m, preload, response) != 0)
				return ENOENT;
			if (own || page_cors_allows_origin(response->origin_tainted ? "null" : origin, (const char *)response->headers.data, response->headers.length, credentials))
				return 0;
			net_response_release(response);
			net_response_init(response);
			return module_refused(m, url, origin);
		}
		ahead = preload;
	}
	if (ahead == NULL)
		return ENOENT;
	return module_read_prefetched(m, url, ahead, origin, credentials, own, response);
}

/*
 * Waits for a preload of the view on its way that the graph needs now, and copies its response into response (the view's
 * callback still fills the preload when it ends).  0 when it came; else (one made on another thread, one the view let go,
 * a request that failed, no memory) the preload is given back, and the caller fetches the URL itself.
 */
static int
module_preload_wait(
	struct page_modules *m,
	struct page_prefetched *preload,
	struct net_response *response)
{
	const struct net_response *came;
	struct net_request *request;
	int status;

	net_response_init(response);
	request = preload->request != NULL ? *preload->request : NULL;
	status = ENOENT;
	if (request != NULL && m->page->loader != NULL && page_client(m->page) == net_loader_own_client(m->page->loader))
		status = net_request_wait(request);
	if (status == 0) {
		came = net_request_response(request);
		response->status = came->status;
		response->origin_changes = came->origin_changes;
		response->origin_tainted = came->origin_tainted;
		status = wb_buffer_append(&response->url, came->url.data, came->url.length);
		if (status == 0)
			status = wb_buffer_append(&response->content_type, came->content_type.data, came->content_type.length);
		if (status == 0)
			status = wb_buffer_append(&response->headers, came->headers.data, came->headers.length);
		if (status == 0)
			status = wb_buffer_append(&response->body, came->body.data, came->body.length);
	}
	if (status != 0) {
		net_response_release(response);
		net_response_init(response);
		preload->used = 0;
	}
	return status;
}

/* Reads what the view fetched ahead for a URL into response as module_fetch_ahead does. */
static int
module_read_prefetched(
	struct page_modules *m,
	const char *url,
	const struct page_prefetched *ahead,
	const char *origin,
	int credentials,
	int own,
	struct net_response *response)
{
	int status;

	/* One whose redirect the rules stopped is as one not fetched: the graph fetches it, and tells of it, once. */
	if (ahead->error == EPERM)
		return ENOENT;
	if (ahead->error != 0)
		return ahead->error;

	/* Another origin's must let the asking origin read it. */
	if (!own && !page_cors_allows_origin(ahead->origin_tainted ? "null" : origin, (const char *)ahead->headers.data, ahead->headers.length, credentials))
		return module_refused(m, url, origin);

	/* Its response, copied. */
	response->status = ahead->status;
	response->origin_changes = ahead->origin_changes;
	response->origin_tainted = ahead->origin_tainted;
	status = wb_buffer_append_string(&response->url, ahead->final_url != NULL ? ahead->final_url : url);
	if (status == 0)
		status = wb_buffer_append(&response->content_type, ahead->mime.data, ahead->mime.length);
	if (status == 0)
		status = wb_buffer_append(&response->headers, ahead->headers.data, ahead->headers.length);
	if (status == 0)
		status = wb_buffer_append(&response->body, ahead->bytes.data, ahead->bytes.length);
	if (status != 0) {
		net_response_release(response);
		net_response_init(response);
	}
	return status;
}

/* Says on the console that a module of another origin does not let origin read it; returns EACCES. */
static int
module_refused(
	struct page_modules *m,
	const char *url,
	const char *origin)
{
	struct bind_window *window;
	struct wb_buffer message;

	window = modules_window(m);
	if (window != NULL) {
		wb_buffer_init(&message);
		if (wb_buffer_printf(&message, "Access to the module script at %s from origin %s was blocked: the response does not allow it (Access-Control-Allow-Origin)",
		    url, origin) == 0)
			bind_console(window, BIND_CONSOLE_ERROR, wb_buffer_string(&message));
		wb_buffer_release(&message);
	}
	return EACCES;
}

/*
 * Asks connect-src of a JSON module's URL, or, with reached not NULL, of the
 * URL its redirects reached; a violation is told, and EINVAL returned when a
 * policy that enforces refuses it.  Returns 0, EINVAL, or an errno value.
 */
static int
module_json_policy(
	struct page_modules *m,
	const char *url,
	const char *reached)
{
	struct bind_csp_request request;
	struct bind_window *window;
	struct wb_buffer from_path;
	int allowed;
	int differs;
	int status;

	/* A window under no policy lets every module load; only a URL other than the one asked for is a redirect's. */
	window = modules_window(m);
	if (window == NULL || window->csp_count == 0)
		return 0;
	if (reached != NULL) {
		differs = strcmp(url, reached);
		if (differs == 0)
			return 0;
	}

	/* A local file's path is named by its file: URL, as for a script. */
	wb_buffer_init(&from_path);
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_CONNECT;
	request.url = url;
	status = 0;
	if (wb_os_path_is_absolute(url)) {
		status = net_url_from_file_path(url, &from_path);
		if (status == 0)
			request.url = wb_buffer_string(&from_path);
	}

	/* After a redirect the URL reached is judged, and an event shows the one asked for. */
	if (reached != NULL) {
		request.url = reached;
		request.asked = url;
		request.redirected = 1;
	}
	allowed = 1;
	if (status == 0)
		status = bind_csp_check(window, &request, &allowed, NULL);
	wb_buffer_release(&from_path);
	if (status != 0)
		return status;
	if (!allowed)
		return EINVAL;
	return 0;
}

/*
 * Refuses the response of the page's own request whose redirects changed
 * origin, unless it lets the request read it (module_left_readable): a CORS
 * fetch stays one once it left.  Returns 0, EACCES, or an errno value.
 */
static int
module_redirect_check(
	struct page_modules *m,
	const char *url,
	const struct net_response *response)
{
	struct wb_buffer origin;
	int credentials;
	int readable;
	int own;
	int status;

	/* A fetch that kept to its origin is as it was asked. */
	if (response->origin_changes == 0)
		return 0;

	/* Another origin's request is asked for the header where it ended already. */
	wb_buffer_init(&origin);
	status = module_request_origin(m, url, &origin, &own);
	if (status != 0 || !own) {
		wb_buffer_release(&origin);
		return status;
	}

	/* The page's own, judged by where it ended. */
	credentials = module_root_options(m, url, NULL, NULL);
	readable = module_left_readable(wb_buffer_string(&origin), response->origin_tainted,
	    (const char *)response->headers.data, response->headers.length, credentials);
	if (!readable)
		status = module_refused(m, url, wb_buffer_string(&origin));
	wb_buffer_release(&origin);
	return status;
}

/*
 * Tells whether the response of the page's own request that left its origin
 * may be read.  After one change of origin the header may name the page's
 * origin; after more the request's origin is none, so it must let "null" (or
 * any, without credentials) read it.
 */
static int
module_left_readable(
	const char *origin,
	int origin_tainted,
	const char *headers,
	size_t length,
	int credentials)
{
	const char *named;
	int readable;

	/* The request's origin as it is now. */
	named = origin;
	if (origin_tainted)
		named = "null";

	/* What the response lets that origin read. */
	readable = page_cors_allows_origin(named, headers, length, credentials);

	/* Succeeded: whether it may be read. */
	return readable;
}

/* Reads the Blob an object URL names as a response: its bytes, its type, the URL (a frame's graph reads the page's own too when it is of the page's origin). */
static int
module_fetch_blob(
	struct page_modules *m,
	const char *url,
	struct net_response *response)
{
	struct bind_window *window;
	struct wb_buffer origin;
	struct wb_buffer own;
	int given;
	int differs;
	int opaque;
	int status;

	window = modules_window(m);
	if (window == NULL)
		return ENOENT;
	status = bind_object_url_bytes(window, url, &response->body);

	/* The page's object URLs are read only for a frame that is of the page's origin (an about:blank one takes it), as a script's are. */
	if (status == ENOENT && m->window != NULL && m->page->window != NULL) {
		wb_buffer_init(&origin);
		wb_buffer_init(&own);
		given = 0;
		status = bind_window_request_origin(m->window, &origin, &given);
		if (status == 0 && given) {
			status = page_origin_text(m->page, &own);
			if (status == 0) {
				opaque = strcmp(wb_buffer_string(&origin), "null");
				differs = strcmp(wb_buffer_string(&origin), wb_buffer_string(&own));
				if (opaque == 0 || differs != 0)
					status = ENOENT;
			}
		}
		wb_buffer_release(&own);
		wb_buffer_release(&origin);
		if (status == 0) {
			window = m->page->window;
			status = bind_object_url_bytes(window, url, &response->body);
		}
	}
	if (status == 0)
		status = bind_object_url_type(window, url, &response->content_type);
	if (status == 0)
		status = wb_buffer_append_string(&response->url, url);
	if (status != 0) {
		net_response_release(response);
		net_response_init(response);
		return status;
	}
	response->status = 200;
	return 0;
}

/* Tells whether a specifier is a URL relative to its module ("/", "./" or "../" first). */
static int
module_specifier_relative(
	const char *specifier)
{
	return strncmp(specifier, "/", 1U) == 0 || strncmp(specifier, "./", 2U) == 0 ||
	    strncmp(specifier, "../", 3U) == 0;
}

/* Compares a text with a lower-case ASCII word, without regard to ASCII case. */
static int
module_ascii_equal(
	const char *text,
	const char *lower)
{
	unsigned char unit;

	for (; *text != '\0' && *lower != '\0'; text++, lower++) {
		unit = (unsigned char)*text;
		if (unit >= 'A' && unit <= 'Z')
			unit = (unsigned char)(unit + 0x20U);
		if (unit != (unsigned char)*lower)
			return 0;
	}
	return *text == '\0' && *lower == '\0';
}

/* Tells whether a Content-Type (the last type of a list) is one a classic script may have: an empty or unreadable one is not. */
static int
module_javascript_mime(
	const struct wb_buffer *type)
{
	const char *mime;
	size_t start;
	size_t end;
	int same;
	int status;

	/* The essence, without its parameters. */
	mime = (const char *)type->data;
	status = page_mime_essence(mime, type->length, &start, &end);
	if (status != 0)
		return 0;

	/* The JavaScript types, whatever their case. */
	same = page_script_mime_javascript(mime + start, end - start);
	return same;
}

/* Reports a module failure without preventing the other scripts or load event. */
static void
module_report(
	struct page_modules *m,
	const char *url,
	int status,
	const struct js_syntax_error *syntax)
{
	struct wb_buffer message;
	struct bind_window *window;
	struct vm_realm *realm;
	const char *missing;
	int written;

	window = modules_window(m);
	realm = modules_realm(m);
	if (window == NULL) {
		if (status == VM_THROWN && realm != NULL)
			realm->exception = VM_VALUE_UNDEFINED;
		return;
	}
	if (status == VM_THROWN) {
		bind_report_exception_at(window, realm->exception, 1U, 1U);
		realm->exception = VM_VALUE_UNDEFINED;
		return;
	}
	wb_buffer_init(&message);
	if (status == EINVAL && syntax->message[0] != '\0') {
		/* A SyntaxError the window reports, with an error event (a RangeError for too deep a source). */
		(void)vm_throw_error(realm, syntax->too_deep ? VM_ERROR_RANGE : VM_ERROR_SYNTAX, syntax->message);
		bind_report_exception_at(window, realm->exception, (unsigned)syntax->line, (unsigned)syntax->column);
		realm->exception = VM_VALUE_UNDEFINED;
		wb_buffer_release(&message);
		return;
	}

	/* The module that did not come is named, which may be one the root imports. */
	missing = NULL;
	if (m->graph != NULL)
		missing = js_module_graph_missing(m->graph);

	/* Else the root, whose run was not begun. */
	if (missing == NULL)
		missing = url;

	/* The message of it. */
	written = wb_buffer_printf(&message, "Failed to load module %s: %s",
	    missing, wb_os_error_text(status));
	if (written == 0)
		bind_console(window, BIND_CONSOLE_ERROR, wb_buffer_string(&message));
	wb_buffer_release(&message);
}

/* Saves the root of a worker's module script, whose text the page holds, in the page's list. */
static int
module_worker_add(
	struct page_modules *m,
	const char *name,
	const uint16_t *units,
	size_t length,
	struct page_inline_module **made)
{
	struct page_inline_module *entry;
	int status;

	*made = NULL;
	entry = calloc(1, sizeof(*entry));
	if (entry == NULL)
		return ENOMEM;

	/* It runs on its own: no document's run of modules counts it. */
	entry->dynamic = 1;
	entry->ran = 1;
	wb_units_init(&entry->source);
	entry->url = strdup(name);
	entry->base = strdup(name);
	status = entry->url != NULL && entry->base != NULL ? 0 : ENOMEM;
	if (status == 0 && length != 0)
		status = wb_units_append(&entry->source, units, length);
	if (status == 0)
		status = wb_vector_push(&m->scripts, &entry);
	if (status != 0) {
		wb_units_release(&entry->source);
		free(entry->url);
		free(entry->base);
		free(entry);
		return status;
	}

	/* Succeeded: the list has the root. */
	*made = entry;
	return 0;
}

/*
 * Tells the console, and no script, why a worker's module script or one of
 * what it imports did not load (the exception the graph left is taken).
 */
static void
module_worker_unloaded(
	struct page_modules *m,
	const char *name,
	int status,
	const struct js_syntax_error *syntax)
{
	struct wb_buffer text;
	struct wb_buffer line;
	struct vm_realm *realm;
	vm_value reason;
	size_t mark;
	int written;

	realm = modules_realm(m);
	wb_buffer_init(&text);
	wb_buffer_init(&line);

	/* What was thrown, what did not parse, or why it did not come. */
	if (status == VM_THROWN) {
		mark = vm_pin_enter(realm->heap);
		vm_pin_local(realm->heap, &reason);
		reason = realm->exception;
		realm->exception = VM_VALUE_UNDEFINED;
		written = js_exception_text(realm, reason, &text);
		vm_pin_leave(realm->heap, mark);
	} else if (syntax->message[0] != '\0') {
		written = wb_buffer_printf(&text, "SyntaxError: %s", syntax->message);
	} else {
		written = wb_buffer_append_string(&text, wb_os_error_text(status));
	}

	/* One line of the console's. */
	if (written == 0)
		written = wb_buffer_printf(&line, "Failed to load module script %s: %s", name, wb_buffer_string(&text));
	if (written == 0)
		bind_console(modules_window(m), BIND_CONSOLE_ERROR, wb_buffer_string(&line));
	wb_buffer_release(&line);
	wb_buffer_release(&text);
}

/* Tells whether the page can fetch a module ahead through its loader. */
static int
module_ahead_ready(
	const struct page_modules *m)
{
	return m->page->loader != NULL && !m->page->closing;
}

/* Finds the entry the table holds for a URL; NULL when there is none. */
static struct page_module_ahead *
module_ahead_find(
	const struct page_modules *m,
	const char *url)
{
	struct page_module_ahead *a;
	size_t index;

	for (index = 0; index < m->ahead.count; index++) {
		a = *(struct page_module_ahead **)wb_vector_at(&m->ahead, index);
		if (strcmp(a->url, url) == 0)
			return a;
	}
	return NULL;
}

/* Makes the table's entry for a URL, which has come (the caller says otherwise). */
static int
module_ahead_new(
	struct page_modules *m,
	const char *url,
	struct page_module_ahead **made)
{
	struct page_module_ahead *a;

	*made = NULL;
	a = calloc(1, sizeof(*a));
	if (a == NULL)
		return ENOMEM;
	net_response_init(&a->response);
	wb_vector_init(&a->children, sizeof(struct page_module_ahead *));
	a->modules = m;
	a->order = m->ahead.count;
	a->state = AHEAD_ARRIVED;
	a->url = strdup(url);
	if (a->url == NULL || wb_vector_push(&m->ahead, &a) != 0) {
		free(a->url);
		free(a);
		return ENOMEM;
	}
	*made = a;
	return 0;
}

/* Lets go of every entry of the table: a request on its way is cancelled, a preload waited for is let go, and the modules not taken are released. */
static void
module_ahead_clear(
	struct page_modules *m)
{
	struct page_module_ahead *a;
	struct page_import *import;
	size_t index;

	/* The waiting calls of import() no longer point at an entry. */
	for (index = 0; index < m->imports.count; index++) {
		import = *(struct page_import **)wb_vector_at(&m->imports, index);
		import->ahead = NULL;
	}
	for (index = 0; index < m->ahead.count; index++) {
		a = *(struct page_module_ahead **)wb_vector_at(&m->ahead, index);
		if (a->request != NULL)
			net_request_cancel(a->request);
		if (a->preload != NULL) {
			a->preload->module_waiter = NULL;
			a->preload->used = 0;
		}
		net_response_release(&a->response);
		js_module_release(a->parsed);
		wb_vector_release(&a->children);
		free(a->url);
		free(a);
	}
	m->ahead.count = 0;
	m->ahead_pending = 0;
}

/* Ends one run that uses the table; the last one to end lets the table go. */
static void
module_ahead_leave(
	struct page_modules *m)
{
	if (m->ahead_users > 0 && --m->ahead_users == 0)
		module_ahead_clear(m);
}

/* The loader's callback for a module fetched ahead: its response is kept, and what it imports starts. */
static void
module_ahead_arrived(
	void *context,
	struct net_request *request)
{
	struct page_module_ahead *a;
	struct page_modules *m;

	a = context;
	m = a->modules;
	a->request = NULL;
	a->error = net_request_error(request);
	if (a->error == 0)
		net_request_take_response(request, &a->response);
	a->state = AHEAD_ARRIVED;
	m->ahead_pending--;

	/* Without memory the graph reads it again itself. */
	(void)module_ahead_run(m);
}

/* Starts an entry's own request, as module_fetch_response would make it (the CORS mode its root asked for, from the origin of the window). */
static int
module_ahead_request(
	struct page_modules *m,
	struct page_module_ahead *a)
{
	struct wb_buffer origin;
	struct wb_buffer referrer;
	struct wb_buffer header;
	struct wb_buffer rules;
	struct net_send send;
	int own;
	int status;

	wb_buffer_init(&origin);
	wb_buffer_init(&referrer);
	wb_buffer_init(&header);
	wb_buffer_init(&rules);
	status = module_request_origin(m, a->url, &origin, &own);
	if (status == 0) {
		memset(&send, 0, sizeof(send));
		status = page_referrer_send(m->page, m->window, &referrer, &send);
		if (a->referrer_policy != 0)
			send.referrer_policy = a->referrer_policy;
	}
	if (status == 0)
		status = module_send_fill(m, a->url, wb_buffer_string(&origin), a->credentials, &header, &send);

	/* A JSON module's redirects are no script's. */
	if (status == 0 && !a->json)
		status = module_hop_rules(m, a->url, a->trusted, &rules);
	if (status == 0 && rules.length != 0) {
		send.hop_check = bind_csp_hop_refused;
		send.hop_rules = wb_buffer_string(&rules);
	}
	if (status == 0)
		status = net_loader_client_send(page_client(m->page), a->url, NET_FETCH_SCRIPT, &send, module_ahead_arrived, a, &a->request);
	wb_buffer_release(&origin);
	wb_buffer_release(&referrer);
	wb_buffer_release(&header);
	wb_buffer_release(&rules);
	if (status != 0) {
		a->request = NULL;
		return status;
	}
	a->state = AHEAD_FLIGHT;
	m->ahead_pending++;
	return 0;
}

/* Gives up an entry's fetch ahead: the graph fetches it as it does without this. */
static void
module_ahead_skip(
	struct page_module_ahead *a)
{
	a->skip = 1;
	a->state = AHEAD_DONE;
}

/*
 * Waits for an entry still on its way: its request is waited for (its callback is then not called), and so is a preload
 * of the view (a preload that cannot be waited for here is let go for a request of the entry's own).  Then it is made
 * into a module.
 */
static int
module_ahead_settle(
	struct page_modules *m,
	struct page_module_ahead *a)
{
	struct page_prefetched *preload;
	int status;

	if (a->state != AHEAD_FLIGHT)
		return module_ahead_run(m);
	if (a->preload != NULL) {
		preload = a->preload;
		preload->module_waiter = NULL;
		a->preload = NULL;
		a->view = NULL;
		m->ahead_pending--;
		if (module_preload_wait(m, preload, &a->response) == 0) {
			a->error = 0;
			a->state = AHEAD_ARRIVED;
			return module_ahead_run(m);
		}
		status = module_ahead_request(m, a);
		if (status != 0) {
			module_ahead_skip(a);
			return status == ENOMEM ? status : 0;
		}
	}
	a->error = net_request_wait(a->request);
	if (a->error == 0)
		net_request_take_response(a->request, &a->response);
	net_request_cancel(a->request);
	a->request = NULL;
	a->state = AHEAD_ARRIVED;
	m->ahead_pending--;
	return module_ahead_run(m);
}

/*
 * Makes the module a text holds, and starts the fetch of each module it imports, in the order the graph loads them; each
 * is noted among the entry's children (none for one the graph has or fetches itself).  An import the graph fails at ends
 * them (a child that says so).  A text that is not a module leaves parsed NULL and marks the entry failed.
 */
static int
module_ahead_parse(
	struct page_modules *m,
	struct page_module_ahead *a,
	const char *base,
	const uint16_t *units,
	size_t length)
{
	struct page_module_ahead *child;
	struct js_module_import_info info;
	struct js_syntax_error syntax;
	struct js_module *module;
	struct wb_buffer spec;
	struct wb_buffer url;
	const char *why;
	size_t index;
	int json;
	int status;

	module = NULL;
	status = js_module_create(modules_realm(m), units, length, &module, &syntax);
	if (status != 0) {
		if (status != ENOMEM)
			a->failed = 1;
		return status == ENOMEM ? status : 0;
	}
	a->parsed = module;
	for (index = 0; status == 0 && index < js_module_import_count(module); index++) {
		child = NULL;
		status = js_module_import_at(module, index, &info);
		if (status != 0)
			break;
		json = 0;
		if (info.has_type) {
			json = info.type_length == 4U && info.type[0] == 'j' && info.type[1] == 's' &&
			    info.type[2] == 'o' && info.type[3] == 'n';
		}
		if (info.unknown_key || (info.has_type && !json)) {
			child = &module_ahead_failure;
			(void)wb_vector_push(&a->children, &child);
			break;
		}
		wb_buffer_init(&spec);
		wb_buffer_init(&url);
		status = wb_units_to_utf8(info.specifier, info.specifier_length, &spec);
		if (status == 0 && (module_resolve_url(m, base, wb_buffer_string(&spec), &url, &why) != 0 || url.length == 0))
			child = &module_ahead_failure;
		else if (status == 0)
			status = module_ahead_start(m, wb_buffer_string(&url), json, a->trusted, 0, a, &child);
		wb_buffer_release(&spec);
		wb_buffer_release(&url);
		if (status == 0)
			status = wb_vector_push(&a->children, &child);
		if (child == &module_ahead_failure)
			break;
	}
	return status == ENOMEM ? status : 0;
}

/* Makes an entry that came into a module (once), and judges it as the graph will. */
static int
module_ahead_process(
	struct page_modules *m,
	struct page_module_ahead *a)
{
	struct wb_units units;
	const unsigned char *bytes;
	size_t length;
	int status;

	a->state = AHEAD_DONE;
	bytes = NULL;
	length = 0;
	if (!module_ahead_usable(m, a, &bytes, &length)) {
		a->failed = 1;
		return 0;
	}
	if (a->json)
		return 0;
	if (length >= 3 && bytes[0] == 0xefU && bytes[1] == 0xbbU && bytes[2] == 0xbfU) {
		bytes += 3;
		length -= 3;
	}
	wb_units_init(&units);
	status = wb_utf8_to_units(bytes, length, &units);
	if (status == 0)
		status = module_ahead_parse(m, a, a->url, units.data, units.length);
	wb_units_release(&units);
	return status;
}

/* Makes each entry that came (and the ones they bring that have come) into a module; one run at a time. */
static int
module_ahead_run(
	struct page_modules *m)
{
	struct page_module_ahead *a;
	size_t index;
	int status;

	if (m->ahead_running)
		return 0;
	m->ahead_running = 1;
	status = 0;
	for (index = 0; status == 0 && index < m->ahead.count; index++) {
		a = *(struct page_module_ahead **)wb_vector_at(&m->ahead, index);
		if (a->state == AHEAD_ARRIVED)
			status = module_ahead_process(m, a);
	}
	m->ahead_running = 0;

	/* What came may make a waiting import() ready. */
	module_imports_check(m);
	return status;
}

/*
 * Tells whether a module that no nonce or 'strict-dynamic' let in is left to the graph: a policy of the window refuses
 * its URL, or the window is a dedicated worker's (whose static imports are asked of another directive).  Nothing is told of a
 * refusal here: the graph judges the URL again when it loads it, and tells then.  Returns 0, or ENOMEM.
 */
static int
module_ahead_refused(
	struct page_modules *m,
	struct bind_window *window,
	const char *url,
	int *refused)
{
	struct bind_csp_request request;
	int allowed;
	int waits;
	int status;

	*refused = 1;
	waits = module_waits(window);
	if (waits || m->loading_worker)
		return 0;

	/* The question the graph asks of an import, quietly. */
	memset(&request, 0, sizeof(request));
	request.kind = BIND_CSP_SCRIPT_ELEM;
	request.url = url;
	request.quiet = 1;
	allowed = 0;
	status = bind_csp_check(window, &request, &allowed, NULL);
	if (status != 0)
		return status;
	*refused = !allowed;
	return 0;
}

/*
 * Puts a module into the table and starts its fetch, unless the graph or the table has it (*made is the table's entry,
 * NULL for none; from is the entry that imports it, NULL for none), the page cannot fetch it through its loader, a policy that has not let its root in refuses it, or it
 * is a JSON module and the window has a policy (each is judged, and reported, once, when the graph loads it).  What the
 * view fetched ahead is read where it is, and a preload of the view on its way is waited for by the page's own graph (not
 * a frame's).  A root whose fetch by the view has not come while the page's document is parsed is left until it comes (or
 * the end of the parse); one the view does not fetch is fetched at once.  A request that cannot be made leaves the module
 * to the graph.
 */
static int
module_ahead_start(
	struct page_modules *m,
	const char *url,
	int json,
	int trusted,
	int root,
	const struct page_module_ahead *from,
	struct page_module_ahead **made)
{
	const struct page_prefetched *view;
	struct page_prefetched *preload;
	struct page_module_ahead *a;
	struct bind_window *window;
	struct wb_buffer origin;
	int credentials;
	int referrer_policy;
	int cors;
	int own;
	int refused;
	int status;

	if (made != NULL)
		*made = NULL;
	if (url[0] == '\0')
		return 0;
	a = module_ahead_find(m, url);
	if (a != NULL) {
		if (made != NULL)
			*made = a;
		return 0;
	}
	if (js_module_graph_has(m->graph, url, json))
		return 0;
	if (!module_ahead_ready(m) || !net_loader_takes(url))
		return 0;
	window = modules_window(m);
	if (window != NULL && window->csp_count != 0 && json)
		return 0;
	if (window != NULL && window->csp_count != 0 && !trusted && !root) {
		status = module_ahead_refused(m, window, url, &refused);
		if (status != 0 || refused)
			return status;
	}
	credentials = module_root_options(m, url, from, &referrer_policy);
	cors = credentials ? PAGE_CORS_CREDENTIALS : PAGE_CORS_ANONYMOUS;
	wb_buffer_init(&origin);
	status = module_request_origin(m, url, &origin, &own);
	if (status != 0) {
		wb_buffer_release(&origin);
		return status == ENOMEM ? status : 0;
	}
	view = page_prefetched_find_cors(m->page, url, cors, wb_buffer_string(&origin));
	if (view == NULL && root == 2 && m->page->parser != NULL && page_prefetch_coming(m->page, url)) {
		wb_buffer_release(&origin);
		return 0;
	}
	status = module_ahead_new(m, url, &a);
	if (status != 0) {
		wb_buffer_release(&origin);
		return status;
	}
	a->json = json;
	a->trusted = trusted;
	a->credentials = credentials;
	a->referrer_policy = referrer_policy;
	a->omit = m->import_credentials == BIND_CREDENTIALS_OMIT;
	if (from != NULL)
		a->omit = from->omit;
	if (view == NULL) {
		preload = page_preload_take(m->page, url, NET_FETCH_SCRIPT, cors, wb_buffer_string(&origin), m == &m->page->modules);
		if (preload != NULL && preload->pending) {
			a->preload = preload;
			preload->module_waiter = m;
			a->state = AHEAD_FLIGHT;
			m->ahead_pending++;
		}
		view = preload;
	}
	wb_buffer_release(&origin);
	a->view = view;
	if (view == NULL) {
		status = module_ahead_request(m, a);
		if (status != 0)
			module_ahead_skip(a);
	}
	if (made != NULL)
		*made = a;
	return status == ENOMEM ? status : 0;
}

/* Puts a root of the page's list into the table: an external one is fetched, an inline one is made (its text is held). */
static int
module_ahead_root(
	struct page_modules *m,
	const struct page_inline_module *entry)
{
	struct page_module_ahead *a;
	int status;

	if (entry->external)
		return module_ahead_start(m, entry->url, 0, entry->trusted, entry->dynamic || m != &m->page->modules ? 1 : 2, NULL, NULL);
	if (!module_ahead_ready(m) || module_ahead_find(m, entry->url) != NULL || js_module_graph_has(m->graph, entry->url, 0))
		return 0;
	status = module_ahead_new(m, entry->url, &a);
	if (status != 0)
		return status;
	a->inline_root = 1;
	a->trusted = entry->trusted;
	a->credentials = entry->credentials || m->import_credentials == BIND_CREDENTIALS_INCLUDE;
	a->omit = m->import_credentials == BIND_CREDENTIALS_OMIT;
	a->referrer_policy = entry->referrer_policy;
	a->state = AHEAD_DONE;
	return module_ahead_parse(m, a, entry->url, entry->source.data, entry->source.length);
}

/*
 * Tells whether a fetched module is one the graph would accept as it is (the judgement of module_fetch_checked, without
 * what it says on the console), and where its bytes are.
 */
static int
module_ahead_usable(
	struct page_modules *m,
	struct page_module_ahead *a,
	const unsigned char **bytes,
	size_t *length)
{
	const struct wb_buffer *type;
	struct wb_buffer origin;
	const char *final_url;
	const char *headers;
	size_t headers_length;
	int credentials;
	int origin_changes;
	int origin_tainted;
	int status;
	int code;
	int own;
	int usable;

	usable = 0;
	credentials = a->credentials;
	wb_buffer_init(&origin);
	status = module_request_origin(m, a->url, &origin, &own);
	if (status != 0)
		goto done;
	if (a->view != NULL) {
		if (a->view->error != 0)
			goto done;
		code = a->view->status;
		origin_changes = a->view->origin_changes;
		origin_tainted = a->view->origin_tainted;
		final_url = a->view->final_url != NULL ? a->view->final_url : a->url;
		type = &a->view->mime;
		headers = (const char *)a->view->headers.data;
		headers_length = a->view->headers.length;
		*bytes = a->view->bytes.data;
		*length = a->view->bytes.length;
	} else {
		if (a->error != 0)
			goto done;
		code = a->response.status;
		origin_changes = a->response.origin_changes;
		origin_tainted = a->response.origin_tainted;
		final_url = wb_buffer_string(&a->response.url);
		type = &a->response.content_type;
		headers = (const char *)a->response.headers.data;
		headers_length = a->response.headers.length;
		*bytes = a->response.body.data;
		*length = a->response.body.length;
	}
	if (code < 200 || code > 299)
		goto done;
	if (a->json ? !module_json_mime(type) : !module_javascript_mime(type))
		goto done;
	if (!own && !page_cors_allows_origin(origin_tainted ? "null" : wb_buffer_string(&origin), headers, headers_length, credentials))
		goto done;
	if (own && origin_changes != 0 &&
	    !module_left_readable(wb_buffer_string(&origin), origin_tainted, headers, headers_length, credentials))
		goto done;
	usable = module_integrity_ok(m, a->url, *bytes, *length);

	/* What its text imports is resolved against where the response came from; one whose base cannot be kept is not used. */
	if (usable && !a->json) {
		status = module_arrival_note(m, a->url, final_url);
		if (status != 0)
			usable = 0;
	}

done:
	wb_buffer_release(&origin);
	return usable;
}

/*
 * Walks the modules the graph will load from an entry, in the order it loads them.  AHEAD_GO: all of them came (or are
 * the graph's to fetch); AHEAD_STOP: the graph fails at one, and loads nothing after it; AHEAD_WAIT: one is still on its
 * way.  With first given, the walk goes on past one on its way (what follows may be needed), and *first is the earliest
 * added of those.  Each entry is walked once in a walk (m->ahead_scan): one met again tells what it told.
 */
static int
module_ahead_scan(
	struct page_modules *m,
	struct page_module_ahead *a,
	struct page_module_ahead **first)
{
	struct page_module_ahead *child;
	size_t index;
	int result;

	if (a == NULL)
		return AHEAD_GO;
	if (a == &module_ahead_failure)
		return AHEAD_STOP;
	if (a->scan == m->ahead_scan)
		return a->scanned;
	a->scan = m->ahead_scan;
	a->scanned = AHEAD_GO;
	if (a->state == AHEAD_FLIGHT) {
		if (first == NULL) {
			a->scanned = AHEAD_WAIT;
			return AHEAD_WAIT;
		}
		if (*first == NULL || a->order < (*first)->order)
			*first = a;
		return AHEAD_GO;
	}
	if (a->failed) {
		a->scanned = AHEAD_STOP;
		return AHEAD_STOP;
	}
	for (index = 0; index < a->children.count; index++) {
		child = *(struct page_module_ahead **)wb_vector_at(&a->children, index);
		result = module_ahead_scan(m, child, first);
		if (result != AHEAD_GO) {
			a->scanned = result;
			return result;
		}
	}
	return AHEAD_GO;
}

/* Waits for what the graphs of roots will load (the table's entries for them, NULL for none), earliest added first. */
static int
module_ahead_wait(
	struct page_modules *m,
	struct page_module_ahead *const *roots,
	size_t count)
{
	struct page_module_ahead *first;
	size_t index;
	int status;

	for (;;) {
		status = module_ahead_run(m);
		if (status != 0)
			return status;
		first = NULL;
		m->ahead_scan++;
		for (index = 0; index < count; index++)
			(void)module_ahead_scan(m, roots[index], &first);
		if (first == NULL)
			return 0;
		status = module_ahead_settle(m, first);
		if (status != 0)
			return status;
	}
}

/* Waits for what the graphs of the parser's roots among the first end of the list that have not run will load. */
static int
module_ahead_wait_roots(
	struct page_modules *m,
	size_t end)
{
	struct page_inline_module *entry;
	struct page_module_ahead **roots;
	size_t count;
	size_t index;
	int status;

	if (m->ahead.count == 0)
		return 0;
	if (end > m->scripts.count)
		end = m->scripts.count;
	roots = calloc(end != 0 ? end : 1U, sizeof(*roots));
	if (roots == NULL)
		return ENOMEM;
	count = 0;
	for (index = 0; index < end; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		if (!entry->dynamic && !entry->ran)
			roots[count++] = module_ahead_find(m, entry->url);
	}
	status = module_ahead_wait(m, roots, count);
	free(roots);
	return status;
}

/*
 * Starts fetching the modules of the roots the page's parser queued so far, and what they import as each comes (the
 * loader's callbacks walk on): the document waits for them before its modules run (page_modules_fetching).  The run of
 * those roots reads what came.
 */
int
page_modules_fetch(
	struct page *page)
{
	int status;

	status = modules_fetch(&page->modules);
	return status;
}

/* Starts fetching the roots a window's parser queued so far, and what they import as each comes. */
static int
modules_fetch(
	struct page_modules *m)
{
	struct page_inline_module *entry;
	size_t index;
	int status;

	if (m->scripts.count == 0 || !module_ahead_ready(m))
		return 0;
	status = module_graph_ensure(m);
	if (status != 0)
		return status;
	if (!m->fetching) {
		m->fetching = 1;
		m->ahead_users++;
	}
	for (index = 0; status == 0 && index < m->scripts.count; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		if (!entry->dynamic && !entry->ran)
			status = module_ahead_root(m, entry);
	}
	if (status == 0)
		status = module_ahead_run(m);
	return status;
}

/*
 * A script the view fetched ahead came while the page's document is parsed: a root of the parser's named by its location,
 * left until it came, is put into the table now, and what it imports starts coming.
 */
int
page_modules_prefetched(
	struct page *page,
	const char *location)
{
	struct page_inline_module *entry;
	struct page_modules *m;
	size_t index;
	int status;

	m = &page->modules;
	if (page->parser == NULL || page->parse_aborted || !m->fetching)
		return 0;
	for (index = 0; index < m->scripts.count; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		if (!entry->external || entry->dynamic || entry->ran || strcmp(entry->url, location) != 0 || module_ahead_find(m, entry->url) != NULL)
			continue;
		status = module_ahead_root(m, entry);
		if (status == 0)
			status = module_ahead_run(m);
		return status;
	}
	return 0;
}

/* Tells whether a module the graph of a root the page's parser queued will load is still on its way. */
int
page_modules_fetching(
	struct page *page)
{
	struct page_inline_module *entry;
	struct page_modules *m;
	size_t index;

	m = &page->modules;
	if (page->parse_aborted || !m->fetching || m->ahead_pending == 0)
		return 0;
	m->ahead_scan++;
	for (index = 0; index < m->scripts.count; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		if (entry->dynamic || entry->ran)
			continue;
		if (module_ahead_scan(m, module_ahead_find(m, entry->url), NULL) == AHEAD_WAIT)
			return 1;
	}
	return 0;
}

/* A preload of the view that an entry waited for ended: it is read, or (when it ended badly) the entry asks for itself. */
void
page_modules_preload_end(
	struct page_modules *m,
	struct page_prefetched *entry)
{
	struct page_module_ahead *a;
	size_t index;

	for (index = 0; index < m->ahead.count; index++) {
		a = *(struct page_module_ahead **)wb_vector_at(&m->ahead, index);
		if (a->preload != entry)
			continue;
		a->preload = NULL;
		m->ahead_pending--;
		a->state = AHEAD_ARRIVED;
		if (entry->error != 0) {
			/* The request failed: it is made again here, as nothing was answered. */
			entry->used = 0;
			a->view = NULL;
			if (!module_ahead_ready(m) || module_ahead_request(m, a) != 0)
				module_ahead_skip(a);
		}
		/* A status the server answered with is kept: it fails the module, and the URL is not asked for again. */
	}
	(void)module_ahead_run(m);
}

/* Ends the fetching the page's parser began, when its parse is given up before the modules run. */
void
page_modules_fetch_end(
	struct page *page)
{
	if (page->modules.fetching) {
		page->modules.fetching = 0;
		module_ahead_leave(&page->modules);
	}
}

/* Lets go of what every module state of the page fetches ahead (before the page's table of what the view fetched goes). */
void
page_modules_cancel(
	struct page *page)
{
	struct page_modules *m;
	size_t index;

	for (index = 0; index < page->frame_modules.count; index++) {
		m = *(struct page_modules **)wb_vector_at(&page->frame_modules, index);
		module_ahead_clear(m);
	}
	module_ahead_clear(&page->modules);
}

/*
 * Hands the graph the module the table made for a URL, so it does not make it again (one still on its way is waited for
 * first).  The module is judged as the graph judges one it fetched (module_fetch_checked), so a policy, a redirect, a type
 * and an integrity are not skipped.
 */
static int
module_take(
	void *context,
	const char *url,
	struct js_module **module)
{
	struct net_response response;
	struct page_module_ahead *a;
	struct page_modules *m;
	int status;

	m = context;
	*module = NULL;
	a = module_ahead_find(m, url);
	if (a == NULL || a->json)
		return 0;
	if (a->state != AHEAD_DONE) {
		status = module_ahead_settle(m, a);
		if (status != 0)
			return status;
	}
	if (a->parsed == NULL)
		return 0;

	/* A response the graph already read (for the same URL as a JSON module) is not the one the module was made from. */
	if (!a->inline_root && a->view == NULL && a->taken)
		return 0;
	if (!a->inline_root) {
		status = module_fetch_checked(m, url, &response);
		if (status != 0)
			return status;
		net_response_release(&response);
	}
	*module = a->parsed;
	a->parsed = NULL;
	return 0;
}

/*
 * Gives module_fetch_response the response the table fetched for a URL (once; what the view fetched ahead, as often as it
 * is asked), waiting for it when it is on its way.  ENOENT: the table has none for it; else what the request ended with, or
 * EACCES when another origin's response does not let origin read it.
 */
static int
module_ahead_take(
	struct page_modules *m,
	const char *url,
	int own,
	const char *origin,
	int credentials,
	struct net_response *response)
{
	struct page_module_ahead *a;
	int status;

	a = module_ahead_find(m, url);
	if (a == NULL || a->skip || a->taken)
		return ENOENT;
	if (a->state == AHEAD_FLIGHT) {
		status = module_ahead_settle(m, a);
		if (status != 0)
			return status;
	}
	if (a->skip)
		return ENOENT;
	if (a->view != NULL)
		return module_read_prefetched(m, url, a->view, origin, credentials, own, response);
	a->taken = 1;
	if (a->error == EPERM)
		return ENOENT;
	if (a->error != 0)
		return a->error;
	*response = a->response;
	net_response_init(&a->response);
	if (!own && !page_cors_allows_origin(response->origin_tainted ? "null" : origin, (const char *)response->headers.data, response->headers.length, credentials)) {
		net_response_release(response);
		net_response_init(response);
		return module_refused(m, url, origin);
	}
	return 0;
}
