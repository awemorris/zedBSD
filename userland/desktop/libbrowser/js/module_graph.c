/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* A page-owned graph of canonical module URLs, instances and dependencies. */

#include "js/js.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* One URL's module remains rooted while the graph owns it. */
struct js_module_graph_entry {
	struct js_module_graph_entry *next;
	char *url;
	/* Whether the module is a JSON module (its URL fetched as JSON and exported as default). */
	int json;
	/* NULL in the list only for a JSON text that was refused (load_state is -1). */
	struct js_module *module;
	struct js_module_graph_entry **dependencies;
	size_t dependency_count;
	int load_state;
	int link_state;
	int eval_state;
	int failure;
	/* The exception a failure threw (VM_THROWN), thrown again to each later importer; its cell is rooted, and read from the root (the collector may move it). */
	vm_value error;
	struct vm_cell *error_cell;
};

/* The host owns URL resolution and source retrieval policy. */
struct js_module_graph {
	struct vm_realm *realm;
	js_module_resolve resolve;
	js_module_fetch fetch;
	js_module_fetch fetch_json;
	js_module_source source;
	js_module_meta meta;
	js_module_take take;
	void *context;
	struct js_module_graph_entry *entries;
};

static struct js_module_graph_entry *module_graph_find(struct js_module_graph *graph,
	const char *url, int json);
static int module_graph_get(struct js_module_graph *graph, const char *url, int json,
	struct js_module_graph_entry **entry, struct js_syntax_error *error);
static int module_graph_json(struct js_module_graph *graph, const struct wb_units *text, struct js_module **module, struct js_syntax_error *error);
static int module_graph_load(struct js_module_graph *graph,
	struct js_module_graph_entry *entry, struct js_syntax_error *error);
static int module_graph_link(struct js_module_graph *graph,
	struct js_module_graph_entry *entry, struct js_syntax_error *error);
static int module_graph_evaluate(struct vm_cover cover, struct js_module_graph *graph, struct js_module_graph_entry *entry);
static int module_graph_fail(struct js_module_graph *graph, struct js_module_graph_entry *entry, int status);
static int module_graph_failure(struct js_module_graph *graph, const struct js_module_graph_entry *entry);

/* Creates a graph; callbacks and their context must outlive it. */
int
js_module_graph_create(
	struct vm_realm *realm,
	js_module_resolve resolve,
	js_module_fetch fetch,
	void *context,
	struct js_module_graph **graph)
{
	struct js_module_graph *created;

	*graph = NULL;
	if (realm == NULL || resolve == NULL || fetch == NULL)
		return EINVAL;
	created = calloc(1, sizeof(*created));
	if (created == NULL)
		return ENOMEM;
	created->realm = realm;
	created->resolve = resolve;
	created->fetch = fetch;
	created->context = context;
	*graph = created;
	return 0;
}

/* Loads, links and evaluates one canonical root and its dependencies. */
int
js_module_graph_run(
	struct js_module_graph *graph,
	const char *url,
	struct js_syntax_error *error)
{
	int status;

	/* The caller says nothing of what it holds. */
	status = js_module_graph_run_covered(VM_COVER_NONE, graph, url, error);
	return status;
}

/*
 * Loads, links and evaluates a root as js_module_graph_run does, for C code
 * that has a cover (vm/gc.h).  The scripts run with the cover; what the host
 * is asked for before them (the URLs, the sources) runs without.
 */
int
js_module_graph_run_covered(
	struct vm_cover cover,
	struct js_module_graph *graph,
	const char *url,
	struct js_syntax_error *error)
{
	struct js_module_graph_entry *entry;
	int status;

	if (graph == NULL || url == NULL || url[0] == '\0' || error == NULL)
		return EINVAL;
	memset(error, 0, sizeof(*error));
	status = module_graph_get(graph, url, 0, &entry, error);
	if (status == 0)
		status = module_graph_load(graph, entry, error);
	if (status == 0)
		status = module_graph_link(graph, entry, error);
	if (status == 0)
		status = module_graph_evaluate(cover, graph, entry);
	return status;
}

/*
 * Loads and links a root and what it imports, and evaluates nothing.
 *
 * js_module_graph_run_covered then only evaluates them.
 */
int
js_module_graph_load(
	struct js_module_graph *graph,
	const char *url,
	struct js_syntax_error *error)
{
	struct js_module_graph_entry *entry;
	int status;

	/* The root, then all it reaches. */
	if (graph == NULL || url == NULL || url[0] == '\0' || error == NULL)
		return EINVAL;
	memset(error, 0, sizeof(*error));
	status = module_graph_get(graph, url, 0, &entry, error);
	if (status == 0)
		status = module_graph_load(graph, entry, error);
	if (status == 0)
		status = module_graph_link(graph, entry, error);
	return status;
}

/* Loads, links and evaluates one module (a JSON module when json) at a canonical URL, and gives its namespace. */
int
js_module_graph_import(
	struct js_module_graph *graph,
	const char *url,
	int json,
	struct js_syntax_error *error,
	vm_value *namespace_object)
{
	struct js_module_graph_entry *entry;
	int status;

	*namespace_object = VM_VALUE_UNDEFINED;
	if (graph == NULL || url == NULL || url[0] == '\0' || error == NULL)
		return EINVAL;
	memset(error, 0, sizeof(*error));
	status = module_graph_get(graph, url, json, &entry, error);
	if (status == 0)
		status = module_graph_load(graph, entry, error);
	if (status == 0)
		status = module_graph_link(graph, entry, error);
	if (status == 0)
		status = module_graph_evaluate(VM_COVER_NONE, graph, entry);
	if (status == 0)
		status = js_module_namespace(entry->module, namespace_object);
	return status;
}

/* Releases all instances before their realm and heap are destroyed. */
void
js_module_graph_release(
	struct js_module_graph *graph)
{
	struct js_module_graph_entry *entry;
	struct js_module_graph_entry *next;

	if (graph == NULL)
		return;
	for (entry = graph->entries; entry != NULL; entry = next) {
		next = entry->next;
		if (entry->error_cell != NULL)
			vm_heap_remove_root(graph->realm->heap, &entry->error_cell);
		js_module_release(entry->module);
		free(entry->dependencies);
		free(entry->url);
		free(entry);
	}
	free(graph);
}

/* Finds one canonical URL already owned by the graph. */
static struct js_module_graph_entry *
module_graph_find(
	struct js_module_graph *graph,
	const char *url,
	int json)
{
	struct js_module_graph_entry *entry;

	for (entry = graph->entries; entry != NULL; entry = entry->next) {
		if (entry->json == json && strcmp(entry->url, url) == 0)
			return entry;
	}
	return NULL;
}

/*
 * Fetches and instantiates a URL once.  A JSON text that is refused stays in
 * the graph with its exception, which each later importer gets again; a URL
 * that could not be fetched is asked for again.
 */
static int
module_graph_get(
	struct js_module_graph *graph,
	const char *url,
	int json,
	struct js_module_graph_entry **entry,
	struct js_syntax_error *error)
{
	struct js_module_graph_entry *found;
	struct wb_units source;
	vm_value metadata;
	struct vm_object *meta_object;
	int refused;
	size_t mark;
	int status;

	*entry = NULL;
	found = module_graph_find(graph, url, json);
	if (found != NULL) {
		*entry = found;
		return module_graph_failure(graph, found);
	}

	/* The entry is visible to cycle traversal after instantiation succeeds. */
	found = calloc(1, sizeof(*found));
	if (found == NULL)
		return ENOMEM;
	found->url = strdup(url);
	if (found->url == NULL) {
		free(found);
		return ENOMEM;
	}
	found->json = json;
	wb_units_init(&source);

	/* A module the host already fetched and parsed is used as it is. */
	status = 0;
	refused = 0;
	if (!json && graph->take != NULL)
		status = graph->take(graph->context, url, &found->module);
	if (status == 0 && found->module == NULL) {
		if (json && graph->fetch_json == NULL)
			status = ENOTSUP;
		else if (json)
			status = graph->fetch_json(graph->context, url, &source);
		else
			status = graph->fetch(graph->context, url, &source);
		if (status == 0 && json) {
			status = module_graph_json(graph, &source, &found->module, error);
			refused = status == VM_THROWN;
		} else if (status == 0) {
			status = js_module_create(graph->realm, source.data, source.length,
			    &found->module, error);
		}
	}
	wb_units_release(&source);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(graph->realm->heap);
	vm_pin_local(graph->realm->heap, &metadata);

	/* The host's metadata for the module's code, before any function is made in it (a JSON module has no code of the page's). */
	if (status == 0 && !json && graph->source != NULL) {
		metadata = VM_VALUE_UNDEFINED;
		status = graph->source(graph->context, url, &metadata);
		if (status == 0) {
			js_module_set_source(found->module, metadata);
		} else {
			js_module_release(found->module);
			found->module = NULL;
		}
	}

	/* The host defines the properties of import.meta of a module that reads it. */
	if (status == 0 && !json && graph->meta != NULL) {
		status = js_module_meta_object(found->module, &meta_object);
		if (status == 0 && meta_object != NULL)
			status = graph->meta(graph->context, url, meta_object);
		if (status != 0) {
			js_module_release(found->module);
			found->module = NULL;
		}
	}

	/* A refused JSON text is kept, without a module, with the exception it threw. */
	if (refused) {
		found->load_state = -1;
		found->next = graph->entries;
		graph->entries = found;
		status = module_graph_fail(graph, found, status);
		return vm_pin_return(graph->realm->heap, mark, status);
	}

	/* Any other failure leaves nothing, so the URL is asked for again. */
	if (status != 0) {
		free(found->url);
		free(found);
		return vm_pin_return(graph->realm->heap, mark, status);
	}
	found->dependency_count = js_module_import_count(found->module);
	if (found->dependency_count != 0) {
		found->dependencies = calloc(found->dependency_count,
		    sizeof(*found->dependencies));
		if (found->dependencies == NULL) {
			js_module_release(found->module);
			free(found->url);
			free(found);
			return vm_pin_return(graph->realm->heap, mark, ENOMEM);
		}
	}
	found->next = graph->entries;
	graph->entries = found;
	*entry = found;
	return vm_pin_return(graph->realm->heap, mark, 0);
}

/* Fetches every module the graph requests, relative to its owner, and tells each module the ones it requests. */
static int
module_graph_load(
	struct js_module_graph *graph,
	struct js_module_graph_entry *entry,
	struct js_syntax_error *error)
{
	struct js_module_graph_entry *target;
	struct js_module_import_info info;
	struct wb_buffer url;
	size_t index;
	int json;
	int status;

	if (entry->load_state == 2 || entry->load_state == 1)
		return 0;
	if (entry->load_state < 0)
		return module_graph_failure(graph, entry);
	entry->load_state = 1;
	status = 0;
	for (index = 0; index < entry->dependency_count; index++) {
		status = js_module_import_at(entry->module, index, &info);
		if (status != 0)
			break;

		/* An attribute other than type is a SyntaxError; a type the host does not know is a TypeError. */
		if (info.unknown_key) {
			status = vm_throw_error(graph->realm, VM_ERROR_SYNTAX, "Invalid import attribute");
			break;
		}
		json = 0;
		if (info.has_type) {
			json = info.type_length == 4U && info.type[0] == 'j' && info.type[1] == 's' &&
			    info.type[2] == 'o' && info.type[3] == 'n';
			if (!json) {
				status = vm_throw_error(graph->realm, VM_ERROR_TYPE, "Invalid module type attribute");
				break;
			}
		}

		/* The module the specifier names. */
		wb_buffer_init(&url);
		status = graph->resolve(graph->context, entry->url, info.specifier,
		    info.specifier_length, &url);
		if (status == 0 && (url.length == 0 || wb_buffer_string(&url)[0] == '\0'))
			status = EINVAL;
		if (status == 0)
			status = module_graph_get(graph, wb_buffer_string(&url), json, &target, error);
		wb_buffer_release(&url);
		if (status != 0)
			break;
		entry->dependencies[index] = target;
		status = js_module_set_requested(entry->module, index, target->module);
		if (status == 0)
			status = module_graph_load(graph, target, error);
		if (status != 0)
			break;
	}
	if (status != 0) {
		entry->load_state = -1;
		return module_graph_fail(graph, entry, status);
	}
	entry->load_state = 2;
	return 0;
}

/* Links each import of a loaded graph to the binding it names, and checks the names each module exports from another. */
static int
module_graph_link(
	struct js_module_graph *graph,
	struct js_module_graph_entry *entry,
	struct js_syntax_error *error)
{
	struct js_module_graph_entry *target;
	struct js_module_import_info info;
	size_t index;
	int status;

	if (entry->link_state == 2 || entry->link_state == 1)
		return 0;
	if (entry->link_state < 0 || entry->load_state < 0)
		return module_graph_failure(graph, entry);
	entry->link_state = 1;
	/* The module's function declarations exist from its link on (a cycle may call them before it runs). */
	status = js_module_instantiate(entry->module);
	for (index = 0; status == 0 && index < entry->dependency_count; index++) {
		status = js_module_import_at(entry->module, index, &info);
		if (status != 0)
			break;
		target = entry->dependencies[index];
		status = module_graph_link(graph, target, error);
		if (status != 0)
			break;
		if (info.local_length == 0U)
			continue;
		status = js_module_link_import(entry->module, info.specifier,
		    info.specifier_length, info.local, info.local_length, target->module,
		    info.imported, info.imported_length);
		if (status != 0)
			break;
	}
	if (status == 0)
		status = js_module_check_exports(entry->module);
	if (status != 0) {
		entry->link_state = -1;
		return module_graph_fail(graph, entry, status);
	}
	entry->link_state = 2;
	return 0;
}

/* Evaluates children before their importer, with cycles visiting each once. */
static int
module_graph_evaluate(
	struct vm_cover cover,
	struct js_module_graph *graph,
	struct js_module_graph_entry *entry)
{
	size_t index;
	int status;

	if (entry->eval_state == 2 || entry->eval_state == 1)
		return 0;
	if (entry->eval_state < 0 || entry->link_state < 0 || entry->load_state < 0)
		return module_graph_failure(graph, entry);
	entry->eval_state = 1;
	for (index = 0; index < entry->dependency_count; index++) {
		status = module_graph_evaluate(cover, graph, entry->dependencies[index]);
		if (status != 0) {
			entry->eval_state = -1;
			return module_graph_fail(graph, entry, status);
		}
	}
	status = js_module_evaluate_covered(cover, entry->module);
	if (status != 0) {
		entry->eval_state = -1;
		return module_graph_fail(graph, entry, status);
	}
	entry->eval_state = 2;
	return 0;
}

/* Records an entry's failure, with the exception it threw (kept for the next importer); returns the status. */
static int
module_graph_fail(
	struct js_module_graph *graph,
	struct js_module_graph_entry *entry,
	int status)
{
	entry->failure = status;
	if (status != VM_THROWN || entry->error_cell != NULL)
		return status;
	entry->error = graph->realm->exception;
	if (vm_value_is_cell(entry->error)) {
		entry->error_cell = vm_value_as_cell(entry->error);
		if (vm_heap_add_root(graph->realm->heap, &entry->error_cell) != 0) {
			entry->error_cell = NULL;
			entry->error = VM_VALUE_UNDEFINED;
		}
	}
	return status;
}

/* Gives an entry's recorded failure again, throwing its exception again when it threw one. */
static int
module_graph_failure(
	struct js_module_graph *graph,
	const struct js_module_graph_entry *entry)
{
	if (entry->failure == VM_THROWN) {
		graph->realm->exception = entry->error;
		if (entry->error_cell != NULL)
			graph->realm->exception = vm_value_cell(entry->error_cell);
	}
	return entry->failure;
}

/*
 * Makes the module of a JSON text.  The text is read by the JSON parser and
 * is never compiled: the module's code is one fixed statement that exports
 * import.meta.value, and the parsed value is put there before the module
 * runs (no script sees this import.meta).  On a failure *module is NULL.
 *
 * What keeps the value alive: the module is made, and value defined on its
 * import.meta, before the text is read; the parser's tracers hold what it
 * makes; only the pinned local holds the value it returns, and it is written
 * to the property at once, a write that allocates nothing (the property is
 * there with the same attributes).  From then on the module's environment, a
 * root, holds import.meta, which holds the value, and after the run the
 * default export holds it too.  The address of import.meta is asked again
 * after the text is read.
 */
static int
module_graph_json(
	struct js_module_graph *graph,
	const struct wb_units *text,
	struct js_module **module,
	struct js_syntax_error *error)
{
	static const char code[] = "export default import.meta.value;";
	struct wb_units source;
	struct vm_heap *heap;
	struct vm_object *meta;
	vm_value value;
	vm_value key;
	size_t mark;
	int status;

	/* The module of the fixed statement. */
	*module = NULL;
	wb_units_init(&source);
	status = wb_utf8_to_units((const unsigned char *)code, sizeof(code) - 1U, &source);
	if (status == 0)
		status = js_module_create(graph->realm, source.data, source.length, module, error);
	wb_units_release(&source);
	if (status != 0)
		return status;

	/* The property the statement reads, made before there is a value. */
	heap = graph->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &value);
	key = vm_key_from_ascii(heap, "value");
	if (key == VM_VALUE_EMPTY)
		status = ENOMEM;
	if (status == 0)
		status = js_module_meta_object(*module, &meta);
	if (status == 0)
		status = vm_object_define(heap, meta, key, VM_VALUE_UNDEFINED, VM_PROPERTY_DEFAULT);

	/* The text's value, written to that property before anything else is allocated. */
	if (status == 0)
		status = js_json_parse_units(graph->realm, text->data, text->length, &value);
	if (status == 0)
		status = js_module_meta_object(*module, &meta);
	if (status == 0)
		status = vm_object_define(heap, meta, key, value, VM_PROPERTY_DEFAULT);
	vm_pin_leave(heap, mark);

	/* A module without its value is not given out. */
	if (status != 0) {
		js_module_release(*module);
		*module = NULL;
	}
	return status;
}

/* Gives the graph the host's way to make the source metadata of a module's code. */
int
js_module_graph_set_source(
	struct js_module_graph *graph,
	js_module_source source)
{
	if (graph == NULL)
		return EINVAL;
	graph->source = source;
	return 0;
}

/* Gives the graph the host's way to define the properties of the import.meta of each module. */
int
js_module_graph_set_meta(
	struct js_module_graph *graph,
	js_module_meta meta)
{
	if (graph == NULL)
		return EINVAL;
	graph->meta = meta;
	return 0;
}

/* Gives the graph the host's way to hand over a module it has already parsed. */
int
js_module_graph_set_take(
	struct js_module_graph *graph,
	js_module_take take)
{
	if (graph == NULL)
		return EINVAL;
	graph->take = take;
	return 0;
}

/* Tells whether the graph already owns the module at a canonical URL. */
int
js_module_graph_has(
	const struct js_module_graph *graph,
	const char *url,
	int json)
{
	const struct js_module_graph_entry *entry;

	if (graph == NULL)
		return 0;
	for (entry = graph->entries; entry != NULL; entry = entry->next) {
		if (entry->json == json && strcmp(entry->url, url) == 0)
			return 1;
	}
	return 0;
}

/* Whether the module at a canonical URL is in the graph, loaded and linked with all it imports: a run that failed after that failed in a script. */
int
js_module_graph_linked(
	struct js_module_graph *graph,
	const char *url)
{
	const struct js_module_graph_entry *entry;

	/* A graph never made holds nothing. */
	if (graph == NULL)
		return 0;

	/* The entry, and whether its link ended well. */
	entry = module_graph_find(graph, url, 0);
	if (entry == NULL || entry->link_state != 2)
		return 0;

	/* Succeeded: the module is linked. */
	return 1;
}

/* Gives the graph the host's way to fetch a JSON module's text. */
int
js_module_graph_set_json_fetch(
	struct js_module_graph *graph,
	js_module_fetch fetch)
{
	if (graph == NULL)
		return EINVAL;
	graph->fetch_json = fetch;
	return 0;
}
