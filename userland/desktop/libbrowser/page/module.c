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
	/* Whether an external root is fetched with credentials (crossorigin="use-credentials"). */
	int credentials;
	/* Inserted by a script: it runs as a task of its own, not after the parse. */
	int dynamic;
	/* A policy's nonce or 'strict-dynamic' let the root in: the modules it imports are let in too. */
	int trusted;
	/* Run at the end of a parse: the end of a later script-created parse does not run it again. */
	int ran;
};

static struct bind_window *modules_window(const struct page_modules *m);
static struct vm_realm *modules_realm(const struct page_modules *m);
static int modules_base(const struct page_modules *m, struct wb_buffer *out);
static int modules_of(struct page *page, struct bind_window *window, int create, struct page_modules **modules);
static void modules_release(struct page_modules *m);
static int modules_run(struct page *page, struct page_modules *m, size_t end);
static int module_resolve(void *context, const char *base, const uint16_t *specifier,
	size_t length, struct wb_buffer *url);
static int module_fetch(void *context, const char *url, struct wb_units *source);
static int module_fetch_json(void *context, const char *url, struct wb_units *source);
static int module_source(void *context, const char *url, vm_value *source);
static int module_meta(void *context, const char *url, struct vm_object *meta);
static int module_meta_resolve(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int module_json_mime(const struct wb_buffer *type);
static int module_add(struct page_modules *m, struct dom_element *script, int dynamic, char **copy);
static int module_csp_check(struct page_modules *m, struct dom_element *script, const char *url, const struct wb_units *text, int *root_trusted);
static int module_graph_ensure(struct page_modules *m);
static int module_run_root(struct page_modules *m, const char *url, struct dom_element *element);
static int module_fetch_response(struct page_modules *m, const char *url, struct net_response *response);
static int module_fetch_blob(struct page_modules *m, const char *url, struct net_response *response);
static int module_fetch_ahead(struct page_modules *m, const char *url, const char *origin, int credentials, int own, struct net_response *response);
static int module_refused(struct page_modules *m, const char *url, const char *origin);
static int module_response_at(const char *url, const struct net_response *response, int *same);
static struct vm_string *module_url_string(struct vm_heap *heap, const char *url);
static int module_specifier_relative(const char *specifier);
static int module_resolve_text(struct page_modules *m, const char *base, const char *href, struct wb_buffer *url);
static int module_ascii_equal(const char *text, const char *lower);
static int module_javascript_mime(const struct wb_buffer *type);
static void module_report(struct page_modules *m, const char *url,
	int status, const struct js_syntax_error *syntax);

/* Starts the page's ordered parser-inserted module list empty. */
void
page_modules_init(
	struct page *page)
{
	page->modules.page = page;
	wb_vector_init(&page->modules.scripts, sizeof(struct page_inline_module *));
	wb_vector_init(&page->frame_modules, sizeof(struct page_modules *));
	wb_vector_init(&page->deferred_scripts, sizeof(void *));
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

/* Finds the module state of a window (the page's own for NULL or the page's window), making one for a frame when create is set; ENOENT: its window is detached. */
static int
modules_of(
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
	size_t index;

	js_module_graph_release(m->graph);
	m->graph = NULL;
	for (index = 0; index < m->scripts.count; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		wb_units_release(&entry->source);
		free(entry->url);
		free(entry->base);
		free(entry->integrity);
		if (entry->element != NULL)
			vm_heap_remove_root(m->page->heap, (struct vm_cell **)&entry->element);
		free(entry);
	}
	wb_vector_release(&m->scripts);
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
	page_deferred_release(page);
	wb_vector_release(&page->deferred_scripts);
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

	status = modules_of(page, window, 1, &m);
	if (status == ENOENT)
		return 0;
	if (status != 0)
		return status;
	return module_add(m, script, 0, NULL);
}

/* Saves a module script a DOM operation inserted; *url is a copy of its root's URL (NULL when its src names none). */
int
page_module_prepare(
	struct page *page,
	struct bind_window *window,
	struct dom_element *script,
	char **url)
{
	struct page_modules *m;
	int status;

	*url = NULL;
	status = modules_of(page, window, 1, &m);
	if (status == ENOENT)
		return 0;
	if (status != 0)
		return status;
	return module_add(m, script, 1, url);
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
	if (status == 0)
		status = bind_csp_check_script(window, script, named, text != NULL ? text->data : NULL, text != NULL ? text->length : 0, 0, &allowed, &trusted);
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
	char **copy)
{
	struct page_inline_module *entry;
	const struct dom_character_data *data;
	struct dom_node *child;
	struct wb_buffer url;
	struct wb_buffer href;
	struct wb_buffer base_text;
	const char *base;
	const char *fragment;
	size_t index;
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
	wb_units_init(&entry->source);
	wb_buffer_init(&url);
	status = 0;

	/* An external root is the resolved src, which the graph fetches when it runs. */
	for (index = 0; index < script->attribute_count; index++) {
		if (script->attributes[index].ns == DOM_NS_NONE &&
		    vm_string_equal_ascii(script->attributes[index].name, "src")) {
			wb_buffer_init(&href);
			status = vm_string_to_utf8(script->attributes[index].value, &href);
			blank = status == 0 && page_url_blank(wb_buffer_string(&href));
			if (status == 0 && !blank)
				status = page_resolve_location(base, wb_buffer_string(&href), &url);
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
				free(entry);
			}

			/* A src that does not resolve is no module to run. */
			if (status == EINVAL || status == ENOENT || status == EACCES)
				return 0;
			return status;
		}
	}
	for (child = script->node.first_child; child != NULL && status == 0; child = child->next) {
		if (child->type != DOM_TEXT && child->type != DOM_CDATA_SECTION)
			continue;
		data = (const struct dom_character_data *)child;
		status = wb_units_append(&entry->source, data->data.data, data->data.length);
	}

	/* A policy may refuse an inline root: it is then no module to run. */
	if (status == 0)
		status = module_csp_check(m, script, NULL, &entry->source, &entry->trusted);
	if (status == EACCES) {
		wb_buffer_release(&url);
		wb_buffer_release(&base_text);
		wb_units_release(&entry->source);
		free(entry);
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
	if (status == 0)
		status = wb_vector_push(&m->scripts, &entry);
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

	status = modules_of(page, window, 0, &m);
	if (status == ENOENT)
		return 0;
	if (status != 0)
		return status;
	return modules_run(page, m, SIZE_MAX);
}

/*
 * Runs the page's own parser-inserted modules among the first end of its list that have not run: a deferred
 * script waits for the modules the parser queued before it, as both wait in one list in document order.
 */
int
page_modules_run_before(
	struct page *page,
	size_t end)
{
	return modules_run(page, &page->modules, end);
}

/* Runs the parser-inserted modules among the first end of a module state's list that have not run. */
static int
modules_run(
	struct page *page,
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

	/* A script inserted a module runs as a task of its own: the ones the parser queued run here. */
	opens = page->stream_opens;
	for (index = 0; index < m->scripts.count && index < end; index++) {

		/* A module that opened the page's document stops the run: the ones its parse queues run at its end. */
		if (m == &page->modules && page->stream_opens != opens)
			break;

		/* A module that removed its own frame stops the rest of its document's modules. */
		if (m->window != NULL && m->window->detached)
			break;
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		if (entry->dynamic || entry->ran)
			continue;
		entry->ran = 1;
		status = module_run_root(m, entry->url, entry->external ? entry->element : NULL);
		if (status != 0)
			return status;
	}
	return 0;
}

/* Drops the page's own parser-inserted modules that have not run: a script opened the document before they did. */
void
page_modules_drop(
	struct page *page)
{
	struct page_inline_module *entry;
	size_t index;

	for (index = 0; index < page->modules.scripts.count; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&page->modules.scripts, index);
		if (!entry->dynamic)
			entry->ran = 1;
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

	status = modules_of(page, window, 1, &m);
	if (status == ENOENT)
		return 0;
	if (status != 0)
		return status;
	return module_run_root(m, url, element);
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
	return js_module_graph_set_meta(m->graph, module_meta);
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

	/* Any other module was fetched from its URL (an absolute one); its errors are not muted, as modules are read with CORS. */
	text = module_url_string(realm->heap, url);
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
	struct page_inline_module *entry;
	struct vm_function *resolve;
	struct vm_string *text;
	struct page_modules *m;
	struct vm_realm *realm;
	const char *base;
	size_t index;
	int status;

	/* An inline module's base is the document's; any other module is at its URL. */
	m = context;
	realm = modules_realm(m);
	base = url;
	for (index = 0; index < m->scripts.count; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		if (!entry->external && entry->base != NULL && strcmp(entry->url, url) == 0) {
			base = entry->base;
			break;
		}
	}

	/* A local file is named by its path: its URL is a file: one. */
	text = module_url_string(realm->heap, base);
	if (text == NULL)
		return ENOMEM;
	status = js_builtin_value(realm, meta, "url", vm_value_cell(text), VM_PROPERTY_DEFAULT);
	if (status != 0)
		return status;

	/* The function keeps the URL it resolves against. */
	resolve = vm_function_create_native(realm, "resolve", 1, module_meta_resolve);
	if (resolve == NULL)
		return ENOMEM;
	resolve->data = vm_value_cell(text);
	vm_heap_barrier(realm->heap, &resolve->object.cell, text);
	return js_builtin_value(realm, meta, "resolve", vm_value_cell(resolve), VM_PROPERTY_DEFAULT);
}

/* import.meta.resolve: resolves a module specifier as an import does (no import map), throwing a TypeError when it names no URL. */
static int
module_meta_resolve(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct net_url base_url;
	struct net_url resolved;
	struct wb_buffer base;
	struct wb_buffer text;
	struct wb_buffer out;
	struct vm_string *specifier;
	struct vm_string *made;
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

	/* Relative to the module for a specifier that starts with /, ./ or ../; any other must be absolute. */
	memset(&base_url, 0, sizeof(base_url));
	memset(&resolved, 0, sizeof(resolved));
	if (module_specifier_relative(wb_buffer_string(&text))) {
		status = net_url_parse(wb_buffer_string(&base), base.length, NULL, &base_url);
		if (status == 0) {
			status = net_url_parse(wb_buffer_string(&text), text.length, &base_url, &resolved);
			net_url_release(&base_url);
		}
	} else {
		status = net_url_parse(wb_buffer_string(&text), text.length, NULL, &resolved);
	}
	if (status != 0 && status != ENOMEM) {
		status = vm_throw_error(realm, VM_ERROR_TYPE, "Failed to resolve module specifier");
		goto done;
	}
	if (status != 0)
		goto done;

	/* The URL, serialized. */
	status = net_url_serialize(&resolved, 0, &out);
	net_url_release(&resolved);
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
	struct js_syntax_error syntax;
	struct bind_window *window;
	size_t index;
	int saved;
	int canceled;
	int blank;
	int status;

	status = module_graph_ensure(m);
	if (status != 0)
		return status;

	/* The graph is not released while a script it runs removes its own frame. */
	window = modules_window(m);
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
	status = blank ? ENOENT : js_module_graph_run(m->graph, url, &syntax);
	m->loading_trusted = saved;
	if (status == ENOMEM) {
		m->busy--;
		return status;
	}
	if (status != 0 && !blank)
		module_report(m, url, status, &syntax);

	/* A script with a src hears load when its graph fetched (even if it threw), else error. */
	if (element != NULL) {
		status = bind_fire_event(window, &element->node, status == 0 || status == VM_THROWN ? "load" : "error", 0, &canceled);
		if (status == ENOMEM) {
			m->busy--;
			return status;
		}
	}
	status = bind_checkpoint(window);
	m->busy--;
	return status;
}

/* Loads a module for import(): through the calling window's graph (a SyntaxError or TypeError is thrown for a module that does not load); the specifier is resolved against the base URL, and source_flags are those of the script that called it. */
int
page_import_module(
	void *context,
	struct bind_window *window,
	const char *specifier,
	const char *base,
	int json,
	unsigned source_flags,
	vm_value *namespace_object)
{
	struct js_syntax_error syntax;
	struct page_modules *m;
	struct wb_buffer key;
	struct page *page;
	int saved;
	int status;

	page = context;
	*namespace_object = VM_VALUE_UNDEFINED;

	/* A removed frame imports nothing, whether or not its module state is still kept. */
	if (window != NULL && window != page->window && window->detached)
		return vm_throw_error(window->realm, VM_ERROR_TYPE, "Failed to fetch dynamically imported module");
	status = modules_of(page, window, 1, &m);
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
	m->busy++;

	/* import() is trusted as the script that called it is: it was let in by a nonce or 'strict-dynamic'. */
	saved = m->loading_trusted;
	m->loading_trusted = (source_flags & VM_SOURCE_CSP_TRUSTED) != 0U;
	status = js_module_graph_import(m->graph, wb_buffer_string(&key), json, &syntax, namespace_object);
	m->loading_trusted = saved;
	m->busy--;
	wb_buffer_release(&key);
	if (status == 0 || status == VM_THROWN || status == ENOMEM)
		return status;
	if (status == EINVAL && syntax.message[0] != '\0')
		return vm_throw_error(modules_realm(m), VM_ERROR_SYNTAX, syntax.message);
	return vm_throw_error(modules_realm(m), VM_ERROR_TYPE, "Failed to fetch dynamically imported module");
}

/*
 * Resolves a dependency against its owning module: with no import map, a
 * specifier that starts with "/", "./" or "../" is relative to the module, any
 * other must be an absolute URL.  One that names no URL throws a TypeError.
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
	struct net_url parsed;
	struct wb_buffer message;
	int status;

	status = 0;
	if (!module_specifier_relative(href)) {
		memset(&parsed, 0, sizeof(parsed));
		status = net_url_parse(href, strlen(href), NULL, &parsed);
		if (status == 0)
			net_url_release(&parsed);
	}
	if (status == 0)
		status = page_resolve_location(base, href, url);
	if (status != 0 && status != ENOMEM) {
		wb_buffer_init(&message);
		status = wb_buffer_printf(&message, "Failed to resolve module specifier \"%s\"", href);
		if (status == 0)
			status = vm_throw_error(modules_realm(m), VM_ERROR_TYPE, wb_buffer_string(&message));
		wb_buffer_release(&message);
	}
	return status;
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
	int same;
	int root;

	m = context;
	for (index = 0; index < m->scripts.count; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		if (!entry->external && strcmp(entry->url, url) == 0)
			return wb_units_append(source, entry->source.data, entry->source.length);
	}

	/* A module no element named is checked unless the script that loads it was let in by a nonce or 'strict-dynamic', which trusts what it imports. */
	if (!m->loading_trusted) {
		root = 0;
		for (index = 0; index < m->scripts.count; index++) {
			entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
			if (entry->external && strcmp(entry->url, url) == 0)
				root = 1;
		}
		if (!root) {
			status = module_csp_check(m, NULL, url, NULL, NULL);
			if (status == EACCES)
				return EINVAL;
			if (status != 0)
				return status;
		}
	}

	status = module_fetch_response(m, url, &response);
	if (status != 0)
		return status;
	status = module_response_at(url, &response, &same);
	if (status != 0) {
		net_response_release(&response);
		return status;
	}
	if (response.status < 200 || response.status > 299 || !same ||
	    !module_javascript_mime(&response.content_type)) {
		net_response_release(&response);
		return EINVAL;
	}
	for (index = 0; index < m->scripts.count; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		if (entry->external && entry->integrity != NULL && strcmp(entry->url, url) == 0 &&
		    !page_integrity_matches(entry->integrity, response.body.data, response.body.length)) {
			net_response_release(&response);
			return EINVAL;
		}
	}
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
 * Tells whether a response is of the URL it was asked for (it was not
 * redirected): its URL, written as a module's URL is (a local file's path),
 * is the same.
 */
static int
module_response_at(
	const char *url,
	const struct net_response *response,
	int *same)
{
	struct wb_buffer final;
	int status;

	*same = strcmp(wb_buffer_string(&response->url), url) == 0;
	if (*same || response->url.length == 0)
		return 0;
	wb_buffer_init(&final);
	status = page_resolve_location(wb_buffer_string(&response->url), wb_buffer_string(&response->url), &final);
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
		return vm_string_from_utf8(heap, url, strlen(url));
	wb_buffer_init(&from_path);
	text = NULL;
	if (net_url_from_file_path(url, &from_path) == 0)
		text = vm_string_from_utf8(heap, wb_buffer_string(&from_path), from_path.length);
	wb_buffer_release(&from_path);
	return text;
}

/* Fetches the text of a JSON module: a same-origin response with a JSON type. */
static int
module_fetch_json(
	void *context,
	const char *url,
	struct wb_units *source)
{
	struct net_response response;
	struct page_modules *m;
	const unsigned char *bytes;
	size_t length;
	int status;

	/* A successful response of a JSON type, read as a module is. */
	m = context;
	status = module_fetch_response(m, url, &response);
	if (status != 0)
		return status;
	if (response.status < 200 || response.status > 299 || !module_json_mime(&response.content_type)) {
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

/* Recognizes a JSON MIME type: application/json, or any type that ends in +json. */
static int
module_json_mime(
	const struct wb_buffer *type)
{
	const unsigned char *bytes;
	size_t start;
	size_t end;
	size_t index;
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
	for (index = 0; index < end - start; index++) {
		unit = bytes[start + index];
		if (unit >= 'A' && unit <= 'Z')
			unit = (unsigned char)(unit + 0x20U);
		lower[index] = (char)unit;
	}
	lower[end - start] = '\0';
	if (strcmp(lower, "application/json") == 0)
		return 1;
	if (end - start > 5U && strcmp(lower + (end - start) - 5U, "+json") == 0)
		return 1;
	return 0;
}

/*
 * Fetches a module's URL as a module script is fetched (the CORS mode): the
 * page's own (its origin, a data: URL, its object URL) is read as it is;
 * another origin's is asked for with the page's Origin, without the page's
 * cookies unless its root asked for credentials, and must allow the page's
 * origin to read it.  Returns 0 or an errno value (EACCES: not allowed).
 */
static int
module_fetch_response(
	struct page_modules *m,
	const char *url,
	struct net_response *response)
{
	struct page_inline_module *entry;
	struct page *page;
	struct wb_buffer origin;
	struct wb_buffer source;
	struct wb_buffer header;
	struct net_send send;
	size_t index;
	int credentials;
	int given;
	int own;
	int status;

	/* An object URL's Blob, and the page's own origin (or the frame's, when its requests are not the page's). */
	page = m->page;
	net_response_init(response);
	if (strncmp(url, "blob:", 5U) == 0)
		return module_fetch_blob(m, url, response);
	wb_buffer_init(&origin);
	given = 0;
	if (m->window != NULL) {
		status = bind_window_request_origin(m->window, &origin, &given);
		if (status != 0) {
			wb_buffer_release(&origin);
			return status;
		}
	}
	if (given)
		own = strncmp(url, "data:", 5U) == 0 || page_origin_owns(wb_buffer_string(&origin), url);
	else
		own = page_url_own_origin(page, url);

	/* The credentials its root asked for, and what the view fetched ahead as this request. */
	credentials = 0;
	for (index = 0; index < m->scripts.count; index++) {
		entry = *(struct page_inline_module **)wb_vector_at(&m->scripts, index);
		if (entry->external && entry->credentials && strcmp(entry->url, url) == 0)
			credentials = 1;
	}
	status = given ? 0 : page_origin_text(page, &origin);
	if (status == 0 && strncmp(url, "data:", 5U) != 0)
		status = module_fetch_ahead(m, url, wb_buffer_string(&origin), credentials, own, response);
	else if (status == 0)
		status = ENOENT;
	if (status != ENOENT) {
		wb_buffer_release(&origin);
		return status;
	}
	if (own) {
		wb_buffer_release(&origin);
		net_http_set_kind(NET_FETCH_SCRIPT);
		status = page_fetch_response(strncmp(url, "data:", 5U) == 0 ? NULL : page_cookies(page), url, url, response);
		net_http_set_kind(NET_FETCH_DOCUMENT);
		return status;
	}

	/* Another origin's, with the credentials its root asked for. */
	wb_buffer_init(&source);
	wb_buffer_init(&header);
	status = wb_buffer_printf(&header, "Origin: %s\r\n", wb_buffer_string(&origin));
	if (status == 0) {
		memset(&send, 0, sizeof(send));
		send.headers = wb_buffer_string(&header);
		status = page_referrer_send(page, m->window, &source, &send);
		if (status == 0)
			status = net_http_fetch_send(credentials ? page_cookies(page) : NULL, url, &send, response);
	}
	wb_buffer_release(&header);
	wb_buffer_release(&source);

	/* Its response must let the page's origin read it. */
	if (status == 0 && !page_cors_allows_origin(wb_buffer_string(&origin), (const char *)response->headers.data, response->headers.length, credentials)) {
		net_response_release(response);
		net_response_init(response);
		status = module_refused(m, url, wb_buffer_string(&origin));
	}
	wb_buffer_release(&origin);
	return status;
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
	int status;

	/* One fetched in this mode from this origin, as it ended. */
	ahead = page_prefetched_find_cors(m->page, url, credentials ? PAGE_CORS_CREDENTIALS : PAGE_CORS_ANONYMOUS, origin);
	if (ahead == NULL)
		return ENOENT;
	if (ahead->error != 0)
		return ahead->error;

	/* Another origin's must let the asking origin read it. */
	if (!own && !page_cors_allows_origin(origin, (const char *)ahead->headers.data, ahead->headers.length, credentials))
		return module_refused(m, url, origin);

	/* Its response, copied. */
	response->status = ahead->status;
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
	struct wb_buffer message;

	wb_buffer_init(&message);
	if (wb_buffer_printf(&message, "Access to the module script at %s from origin %s was blocked: the response does not allow it (Access-Control-Allow-Origin)",
	    url, origin) == 0)
		bind_console(modules_window(m), BIND_CONSOLE_ERROR, wb_buffer_string(&message));
	wb_buffer_release(&message);
	return EACCES;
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
	int given;
	int status;

	window = modules_window(m);
	if (window == NULL)
		return ENOENT;
	status = bind_object_url_bytes(window, url, &response->body);

	/* The page's own object URLs only for a frame that is of the page's origin. */
	if (status == ENOENT && m->window != NULL && m->page->window != NULL) {
		wb_buffer_init(&origin);
		given = 0;
		status = bind_window_request_origin(m->window, &origin, &given);
		wb_buffer_release(&origin);
		if (status == 0 && !given) {
			window = m->page->window;
			status = bind_object_url_bytes(window, url, &response->body);
		} else if (status == 0) {
			status = ENOENT;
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

/* Recognizes the JavaScript MIME essence, allowing ordinary parameters. */
static int
module_javascript_mime(
	const struct wb_buffer *type)
{
	static const char *const accepted[] = {
		"text/javascript", "application/javascript",
		"text/ecmascript", "application/ecmascript"
	};
	const unsigned char *bytes;
	size_t start;
	size_t end;
	size_t index;
	size_t kind;
	unsigned char unit;
	int same;

	bytes = type->data;
	start = 0;
	while (start < type->length && (bytes[start] == ' ' || bytes[start] == '\t'))
		start++;
	end = start;
	while (end < type->length && bytes[end] != ';')
		end++;
	while (end > start && (bytes[end - 1] == ' ' || bytes[end - 1] == '\t'))
		end--;
	for (kind = 0; kind < sizeof(accepted) / sizeof(accepted[0]); kind++) {
		if (end - start != strlen(accepted[kind]))
			continue;
		same = 1;
		for (index = 0; index < end - start; index++) {
			unit = bytes[start + index];
			if (unit >= 'A' && unit <= 'Z')
				unit = (unsigned char)(unit + 0x20U);
			if (unit != (unsigned char)accepted[kind][index]) {
				same = 0;
				break;
			}
		}
		if (same)
			return 1;
	}
	return 0;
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
	int written;

	window = modules_window(m);
	realm = modules_realm(m);
	if (status == VM_THROWN) {
		bind_report_exception_at(window, realm->exception, 1U, 1U);
		realm->exception = VM_VALUE_UNDEFINED;
		return;
	}
	wb_buffer_init(&message);
	if (status == EINVAL && syntax->message[0] != '\0') {
		/* A SyntaxError the window reports, with an error event. */
		(void)vm_throw_error(realm, VM_ERROR_SYNTAX, syntax->message);
		bind_report_exception_at(window, realm->exception, (unsigned)syntax->line, (unsigned)syntax->column);
		realm->exception = VM_VALUE_UNDEFINED;
		wb_buffer_release(&message);
		return;
	} else
		written = wb_buffer_printf(&message, "Failed to load module %s: %s",
		    url, wb_os_error_text(status));
	if (written == 0)
		bind_console(window, BIND_CONSOLE_ERROR, wb_buffer_string(&message));
	wb_buffer_release(&message);
}
