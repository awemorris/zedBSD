/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A page-owned graph of canonical module URLs, instances and dependencies.
 *
 * The graph is evaluated in the order of ECMAScript's Cyclic Module Records:
 * a module that awaits at its top level, and every module that imports one,
 * is evaluating-async until what it waits for has ended.  The modules of a
 * cycle share the state of the one the walk entered first (its cycle root),
 * and the reactions of a module's promise go on with the modules waiting.
 */

#include "js/js.h"
#include "js/builtin.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* Where an entry is in its evaluation; one that failed stays failed. */
enum {
	MODULE_EVAL_FAILED = -1,
	MODULE_EVAL_NONE,
	MODULE_EVAL_EVALUATING,
	MODULE_EVAL_DONE,
	MODULE_EVAL_ASYNC
};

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
	/* The evaluation that entered it last, its place in that walk, the lowest place it reaches, and the next module of the walk's stack. */
	unsigned run;
	size_t dfs_index;
	size_t dfs_ancestor;
	struct js_module_graph_entry *stack_next;
	/* The module of its cycle the walk entered first, set as the walk leaves the cycle. */
	struct js_module_graph_entry *cycle_root;
	/* How many modules it waits for, and the modules that wait for it (struct js_module_graph_entry *). */
	size_t pending;
	struct wb_vector parents;
	/* Its place among the modules that run asynchronously, the order they go on in (0: not waiting, or ended). */
	uint64_t order;
	/* The promise of its end, made when an evaluation is asked of it while it waits, and the cell its reactions find it by; both rooted while set. */
	struct vm_cell *promise;
	struct vm_cell *link;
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
	/* The place the next asynchronous module takes, the number of the last evaluation, and how many evaluations are on the stack now. */
	uint64_t next_order;
	unsigned run;
	unsigned evaluating;
	js_module_hold hold;
	/* The URL the last run could not load a module from (owned; NULL: every one came). */
	char *missing;
};

/* One evaluation under way: its number, the next depth-first place and the modules it has entered and not yet left. */
struct module_walk {
	unsigned run;
	size_t index;
	struct js_module_graph_entry *stack;
};

/* What a reaction of a module's promise finds its module by; the graph clears it as it goes, as a promise may outlive it. */
struct module_link {
	struct vm_cell cell;
	struct js_module_graph *graph;
	struct js_module_graph_entry *entry;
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
static int module_graph_evaluate(struct vm_cover cover, struct js_module_graph *graph, struct js_module_graph_entry *entry, vm_value *evaluation);
static int module_graph_visit(struct vm_cover cover, struct js_module_graph *graph, struct js_module_graph_entry *entry, struct module_walk *walk);
static int module_graph_requested_before(const struct js_module_graph_entry *entry, size_t index);
static int module_graph_start(struct vm_cover cover, struct js_module_graph *graph, struct js_module_graph_entry *entry);
static int module_graph_link_cell(struct js_module_graph *graph, struct js_module_graph_entry *entry);
static int module_graph_reaction(struct js_module_graph *graph, vm_native native, const struct js_module_graph_entry *entry, vm_value *function);
static int module_graph_fulfilled(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int module_graph_rejected(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int module_graph_react(struct vm_realm *realm, int rejected, vm_value reason);
static int module_graph_done(struct js_module_graph *graph, struct js_module_graph_entry *entry);
static int module_graph_resume(struct js_module_graph *graph, struct js_module_graph_entry *entry);
static int module_graph_gather(struct js_module_graph_entry *entry, struct wb_vector *ready);
static int module_graph_order_compare(const void *left, const void *right);
static int module_graph_reject(struct js_module_graph *graph, struct js_module_graph_entry *entry, vm_value reason);
static int module_graph_settle(struct js_module_graph *graph, struct js_module_graph_entry *entry);
static int module_graph_promise(struct js_module_graph *graph, struct js_module_graph_entry *entry);
static int module_graph_record(struct js_module_graph *graph, struct js_module_graph_entry *entry, int status, vm_value exception);
static int module_graph_fail(struct js_module_graph *graph, struct js_module_graph_entry *entry, int status);
static int module_graph_failure(struct js_module_graph *graph, const struct js_module_graph_entry *entry);

/* The cell a module's reactions hold: it refers to nothing of the heap. */
static const struct vm_cell_type module_link_type = { "module link", NULL, NULL, VM_CELL_LEAF };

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

/*
 * Loads, links and evaluates a root and its dependencies, for C code that has
 * a cover (vm/gc.h).  The scripts run with the cover; what the host is asked
 * for before them (the URLs, the sources) runs without.  Returns 0 with
 * *evaluation undefined when the evaluation has ended well, 0 with *evaluation
 * a pending promise when a module still awaits (the caller adds its reaction
 * before the microtasks run), and an error or VM_THROWN when it failed at
 * once.  evaluation is a slot the caller pinned.
 */
int
js_module_graph_run_covered(
	struct vm_cover cover,
	struct js_module_graph *graph,
	const char *url,
	struct js_syntax_error *error,
	vm_value *evaluation)
{
	struct js_module_graph_entry *entry;
	int status;

	if (graph == NULL || url == NULL || url[0] == '\0' || error == NULL || evaluation == NULL)
		return EINVAL;
	*evaluation = VM_VALUE_UNDEFINED;
	memset(error, 0, sizeof(*error));

	/* Nothing is missing of this run yet. */
	free(graph->missing);
	graph->missing = NULL;

	/* The root and what it imports, loaded, linked and run. */
	status = module_graph_get(graph, url, 0, &entry, error);
	if (status == 0)
		status = module_graph_load(graph, entry, error);
	if (status == 0)
		status = module_graph_link(graph, entry, error);
	if (status == 0)
		status = module_graph_evaluate(cover, graph, entry, evaluation);
	return status;
}

/*
 * Gives the URL the last run could not load a module from (the root's or an
 * import's), or NULL when every module came.  The string is the graph's until
 * its next run.
 */
const char *
js_module_graph_missing(
	const struct js_module_graph *graph)
{
	return graph->missing;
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

/*
 * Loads, links and evaluates one module (a JSON module when json) at a
 * canonical URL, and gives its namespace and, as js_module_graph_run_covered
 * does, the promise of its evaluation when a module still awaits.  Both are
 * slots the caller pinned.
 */
int
js_module_graph_import(
	struct js_module_graph *graph,
	const char *url,
	int json,
	struct js_syntax_error *error,
	vm_value *namespace_object,
	vm_value *evaluation)
{
	struct js_module_graph_entry *entry;
	int status;

	*namespace_object = VM_VALUE_UNDEFINED;
	*evaluation = VM_VALUE_UNDEFINED;
	if (graph == NULL || url == NULL || url[0] == '\0' || error == NULL)
		return EINVAL;
	memset(error, 0, sizeof(*error));
	status = module_graph_get(graph, url, json, &entry, error);
	if (status == 0)
		status = module_graph_load(graph, entry, error);
	if (status == 0)
		status = module_graph_link(graph, entry, error);
	if (status == 0)
		status = module_graph_evaluate(VM_COVER_NONE, graph, entry, evaluation);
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
		if (entry->promise != NULL)
			vm_heap_remove_root(graph->realm->heap, &entry->promise);

		/* A promise may still hold a reaction: it finds no module from here on. */
		if (entry->link != NULL) {
			((struct module_link *)entry->link)->graph = NULL;
			((struct module_link *)entry->link)->entry = NULL;
			vm_heap_remove_root(graph->realm->heap, &entry->link);
		}
		wb_vector_release(&entry->parents);
		js_module_release(entry->module);
		free(entry->dependencies);
		free(entry->url);
		free(entry);
	}
	free(graph->missing);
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
	int loaded;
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
	wb_vector_init(&found->parents, sizeof(struct js_module_graph_entry *));
	wb_units_init(&source);

	/* A module the host already fetched and parsed is used as it is. */
	status = 0;
	refused = 0;
	loaded = 1;
	if (!json && graph->take != NULL)
		status = graph->take(graph->context, url, &found->module);
	if (status != 0)
		loaded = 0;

	/* Any other is read from its text. */
	if (status == 0 && found->module == NULL) {
		if (json && graph->fetch_json == NULL)
			status = ENOTSUP;
		else if (json)
			status = graph->fetch_json(graph->context, url, &source);
		else
			status = graph->fetch(graph->context, url, &source);
		if (status != 0)
			loaded = 0;

		/* The module its text holds. */
		if (status == 0 && json) {
			status = module_graph_json(graph, &source, &found->module, error);
			refused = status == VM_THROWN;
		} else if (status == 0) {
			status = js_module_create(graph->realm, source.data, source.length,
			    &found->module, error);
		}
	}
	wb_units_release(&source);

	/* The URL nothing came from is kept for the one who reports the run. */
	if (!loaded) {
		free(graph->missing);
		graph->missing = strdup(url);
	}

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

/*
 * Evaluates a module and all it imports (ECMAScript's Evaluate): *evaluation
 * is undefined when the evaluation has ended well, or the promise of its end
 * when it waits.  One that failed throws again what it threw.
 */
static int
module_graph_evaluate(
	struct vm_cover cover,
	struct js_module_graph *graph,
	struct js_module_graph_entry *entry,
	vm_value *evaluation)
{
	struct js_module_graph_entry *left;
	struct module_walk walk;
	int status;

	*evaluation = VM_VALUE_UNDEFINED;

	/* A module already evaluated answers with the state of its cycle. */
	if (entry->eval_state == MODULE_EVAL_DONE || entry->eval_state == MODULE_EVAL_ASYNC)
		entry = entry->cycle_root;

	/* One that failed, or whose graph did, is not run. */
	if (entry->eval_state == MODULE_EVAL_FAILED || entry->link_state < 0 || entry->load_state < 0)
		return module_graph_failure(graph, entry);

	/* One not run yet is walked, with a stack of its own. */
	if (entry->eval_state == MODULE_EVAL_NONE) {
		graph->run++;
		walk.run = graph->run;
		walk.index = 0;
		walk.stack = NULL;
		graph->evaluating++;
		status = module_graph_visit(cover, graph, entry, &walk);
		graph->evaluating--;
		if (status != 0) {
			/* Every module still on the stack fails with the same exception. */
			while (walk.stack != NULL) {
				left = walk.stack;
				walk.stack = left->stack_next;
				left->eval_state = MODULE_EVAL_FAILED;
				left->order = 0;
				left->cycle_root = left;
				(void)module_graph_fail(graph, left, status);
			}
			return status;
		}
	}

	/* One that ended, or one an outer evaluation is walking, has nothing to wait for here. */
	if (entry->eval_state != MODULE_EVAL_ASYNC)
		return 0;

	/* The caller waits on the promise of its end. */
	status = module_graph_promise(graph, entry);
	if (status != 0)
		return status;
	*evaluation = vm_value_cell(entry->promise);

	/* Succeeded: the evaluation is under way. */
	return 0;
}

/*
 * Walks a module depth first (ECMAScript's InnerModuleEvaluation): the
 * modules it imports first, then its own body, which waits when a module it
 * imports does.
 */
static int
module_graph_visit(
	struct vm_cover cover,
	struct js_module_graph *graph,
	struct js_module_graph_entry *entry,
	struct module_walk *walk)
{
	struct js_module_graph_entry *target;
	struct js_module_graph_entry *left;
	size_t index;
	int awaits;
	int before;
	int status;

	/* A module that failed gives its failure. */
	if (entry->eval_state == MODULE_EVAL_FAILED || entry->link_state < 0 || entry->load_state < 0)
		return module_graph_failure(graph, entry);

	/* One entered or ended before is not walked again. */
	if (entry->eval_state != MODULE_EVAL_NONE)
		return 0;

	/* The module goes onto the walk's stack. */
	entry->eval_state = MODULE_EVAL_EVALUATING;
	entry->run = walk->run;
	entry->dfs_index = walk->index;
	entry->dfs_ancestor = walk->index;
	entry->pending = 0;
	walk->index++;
	entry->stack_next = walk->stack;
	walk->stack = entry;

	/* The modules it imports, each once and in the order it names them. */
	for (index = 0; index < entry->dependency_count; index++) {
		before = module_graph_requested_before(entry, index);
		if (before)
			continue;
		target = entry->dependencies[index];
		status = module_graph_visit(cover, graph, target, walk);
		if (status != 0)
			return status;

		/* One on this walk's stack is in a cycle with this module; one an outer evaluation is walking is taken as ended. */
		if (target->eval_state == MODULE_EVAL_EVALUATING) {
			if (target->run != walk->run)
				continue;
			if (target->dfs_ancestor < entry->dfs_ancestor)
				entry->dfs_ancestor = target->dfs_ancestor;
		} else {
			target = target->cycle_root;
			if (target->eval_state == MODULE_EVAL_FAILED)
				return module_graph_failure(graph, target);
		}

		/* One that runs asynchronously is waited for. */
		if (target->order != 0U) {
			status = wb_vector_push(&target->parents, &entry);
			if (status != 0)
				return status;
			entry->pending++;
		}
	}

	/* A module that awaits, or waits for one, is asynchronous: it starts once it waits for nothing. */
	awaits = js_module_awaits(entry->module);
	if (entry->pending > 0U || awaits) {
		graph->next_order++;
		entry->order = graph->next_order;
		if (entry->pending == 0U) {
			status = module_graph_start(cover, graph, entry);
			if (status != 0)
				return status;
		}
	} else {
		status = js_module_evaluate_covered(cover, entry->module);
		if (status != 0)
			return status;
	}

	/* Only the first module of a cycle leaves the stack, with the whole cycle. */
	if (entry->dfs_ancestor != entry->dfs_index)
		return 0;

	/* Leaves the stack down to this module; each takes its new state. */
	do {
		left = walk->stack;
		walk->stack = left->stack_next;
		left->cycle_root = entry;
		if (left->order != 0U)
			left->eval_state = MODULE_EVAL_ASYNC;
		else
			left->eval_state = MODULE_EVAL_DONE;
	} while (left != entry);

	/* Succeeded: the module ran, or waits. */
	return 0;
}

/* Whether an earlier import of the module names the same module (two import statements of one module are one request). */
static int
module_graph_requested_before(
	const struct js_module_graph_entry *entry,
	size_t index)
{
	size_t other;

	/* The requests before this one. */
	for (other = 0; other < index; other++) {
		if (entry->dependencies[other] == entry->dependencies[index])
			return 1;
	}

	/* Succeeded: this is the first of its module. */
	return 0;
}

/* Starts a module that awaits, and has the graph go on when its promise settles (ECMAScript's ExecuteAsyncModule). */
static int
module_graph_start(
	struct vm_cover cover,
	struct js_module_graph *graph,
	struct js_module_graph_entry *entry)
{
	struct vm_heap *heap;
	vm_value promise;
	vm_value fulfilled;
	vm_value rejected;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	heap = graph->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &promise);
	vm_pin_local(heap, &fulfilled);
	vm_pin_local(heap, &rejected);

	/* The body runs to its first await, or its end. */
	status = js_module_start_covered(cover, entry->module, &promise);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* The two reactions find this module by the cell they hold. */
	status = module_graph_link_cell(graph, entry);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	status = module_graph_reaction(graph, module_graph_fulfilled, entry, &fulfilled);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	status = module_graph_reaction(graph, module_graph_rejected, entry, &rejected);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* The promise settles in a microtask of its own, never within this call. */
	status = vm_promise_then(graph->realm, promise, fulfilled, rejected, VM_VALUE_UNDEFINED, VM_VALUE_EMPTY, VM_VALUE_EMPTY);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: the module runs, and the graph will hear of its end. */
	return vm_pin_return(heap, mark, 0);
}

/* Makes the cell an entry's reactions hold, once, rooted while the graph has it. */
static int
module_graph_link_cell(
	struct js_module_graph *graph,
	struct js_module_graph_entry *entry)
{
	struct module_link *made;
	int status;

	/* One made before serves again. */
	if (entry->link != NULL)
		return 0;

	/* The cell, filled before anything else allocates. */
	made = vm_heap_alloc(graph->realm->heap, &module_link_type, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->graph = graph;
	made->entry = entry;

	/* Rooted until the graph goes. */
	entry->link = &made->cell;
	status = vm_heap_add_root(graph->realm->heap, &entry->link);
	if (status != 0) {
		entry->link = NULL;
		return status;
	}

	/* Succeeded: the entry has its cell. */
	return 0;
}

/* Makes one reaction function, which holds an entry's cell. */
static int
module_graph_reaction(
	struct js_module_graph *graph,
	vm_native native,
	const struct js_module_graph_entry *entry,
	vm_value *function)
{
	struct vm_heap *heap;
	struct vm_function *made;
	int status;

	/* The function, named "". */
	heap = graph->realm->heap;
	status = js_builtin_function(graph->realm, "", 1, native, NULL, &made);
	if (status != 0)
		return status;

	/* The cell is read from the entry's root after the function is made, as the collector may have moved it. */
	made->data = vm_value_cell(entry->link);
	vm_heap_barrier_value(heap, &made->object.cell, made->data);

	/* Succeeded: the function. */
	*function = vm_value_cell(made);
	return 0;
}

/* The reaction of a module's promise that fulfilled. */
static int
module_graph_fulfilled(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The modules that waited go on. */
	*result = VM_VALUE_UNDEFINED;
	status = module_graph_react(realm, 0, VM_VALUE_UNDEFINED);
	if (status != 0)
		return status;

	/* Succeeded: the graph went on. */
	return 0;
}

/* The reaction of a module's promise that was rejected. */
static int
module_graph_rejected(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);

	/* The modules that waited fail with the reason. */
	*result = VM_VALUE_UNDEFINED;
	status = module_graph_react(realm, 1, js_argument(args, count, 0));
	if (status != 0)
		return status;

	/* Succeeded: the failure reached them. */
	return 0;
}

/* Goes on with the graph of the reaction running now, unless the graph went first. */
static int
module_graph_react(
	struct vm_realm *realm,
	int rejected,
	vm_value reason)
{
	struct js_module_graph *graph;
	struct js_module_graph_entry *entry;
	const struct module_link *link;
	const struct vm_function *callee;
	int status;

	/* The module the running function was made for, read before anything can collect. */
	callee = js_builtin_callee(realm);
	link = (const struct module_link *)vm_value_as_cell(callee->data);
	graph = link->graph;
	entry = link->entry;
	if (entry == NULL)
		return 0;

	/* The host keeps the graph while the modules it runs on its own may remove their frame. */
	if (graph->hold != NULL)
		graph->hold(graph->context, 1);
	graph->evaluating++;
	if (rejected)
		status = module_graph_reject(graph, entry, reason);
	else
		status = module_graph_done(graph, entry);
	graph->evaluating--;

	/* The graph may go from here on. */
	if (graph->hold != NULL)
		graph->hold(graph->context, 0);
	if (status != 0)
		return status;

	/* Succeeded: the graph went on. */
	return 0;
}

/*
 * Ends a module whose body ended well (ECMAScript's
 * AsyncModuleExecutionFulfilled): settles its promise and runs, in the order
 * they became asynchronous, the modules that waited for it alone.
 */
static int
module_graph_done(
	struct js_module_graph *graph,
	struct js_module_graph_entry *entry)
{
	struct js_module_graph_entry *next;
	struct wb_vector ready;
	size_t index;
	int status;

	/* One that failed meanwhile goes no further. */
	if (entry->eval_state != MODULE_EVAL_ASYNC)
		return 0;
	entry->order = 0;
	entry->eval_state = MODULE_EVAL_DONE;
	status = module_graph_settle(graph, entry);
	if (status != 0)
		return status;

	/* The modules that wait for nothing any more. */
	wb_vector_init(&ready, sizeof(struct js_module_graph_entry *));
	status = module_graph_gather(entry, &ready);

	/* They go on in the order they became asynchronous. */
	if (status == 0 && ready.count > 1U)
		qsort(ready.items, ready.count, sizeof(struct js_module_graph_entry *), module_graph_order_compare);
	for (index = 0; status == 0 && index < ready.count; index++) {
		next = *(struct js_module_graph_entry **)wb_vector_at(&ready, index);
		status = module_graph_resume(graph, next);
	}
	wb_vector_release(&ready);
	if (status != 0)
		return status;

	/* Succeeded: the modules that could go on did. */
	return 0;
}

/* Runs a module that has nothing to wait for any more. */
static int
module_graph_resume(
	struct js_module_graph *graph,
	struct js_module_graph_entry *entry)
{
	struct vm_heap *heap;
	vm_value reason;
	size_t mark;
	int awaits;
	int status;

	/* One that failed while an earlier one ran is left. */
	if (entry->eval_state != MODULE_EVAL_ASYNC)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	heap = graph->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &reason);

	/* One that awaits starts, and ends in a microtask of its own; another runs here and ends at once. */
	awaits = js_module_awaits(entry->module);
	if (awaits)
		status = module_graph_start(VM_COVER_NONE, graph, entry);
	else
		status = js_module_evaluate_covered(VM_COVER_NONE, entry->module);

	/* What it threw fails it and the modules that wait for it. */
	if (status == VM_THROWN) {
		reason = graph->realm->exception;
		graph->realm->exception = VM_VALUE_UNDEFINED;
		status = module_graph_reject(graph, entry, reason);
		return vm_pin_return(heap, mark, status);
	}

	/* A module that started is heard of later; one that could not run stops here. */
	if (status != 0 || awaits)
		return vm_pin_return(heap, mark, status);

	/* The module that ran has ended. */
	status = module_graph_done(graph, entry);
	return vm_pin_return(heap, mark, status);
}

/* Gathers the modules that wait for nothing once an entry ended (ECMAScript's GatherAvailableAncestors). */
static int
module_graph_gather(
	struct js_module_graph_entry *entry,
	struct wb_vector *ready)
{
	struct js_module_graph_entry *parent;
	size_t index;
	int awaits;
	int status;

	/* Each module that waits for this one, once for each time it asked. */
	for (index = 0; index < entry->parents.count; index++) {
		parent = *(struct js_module_graph_entry **)wb_vector_at(&entry->parents, index);

		/* One that failed, or whose cycle did, waits for nothing; asked before the count goes down. */
		if (parent->eval_state != MODULE_EVAL_ASYNC)
			continue;
		if (parent->cycle_root->eval_state == MODULE_EVAL_FAILED)
			continue;

		/* One already in the list has nothing left to count. */
		if (parent->pending == 0U)
			continue;
		parent->pending--;
		if (parent->pending != 0U)
			continue;
		status = wb_vector_push(ready, &parent);
		if (status != 0)
			return status;

		/* One that awaits lets its own importers wait until it ends; another ends as it runs, so they go on with it. */
		awaits = js_module_awaits(parent->module);
		if (!awaits) {
			status = module_graph_gather(parent, ready);
			if (status != 0)
				return status;
		}
	}

	/* Succeeded: the list has them. */
	return 0;
}

/* Orders two modules by the order they became asynchronous. */
static int
module_graph_order_compare(
	const void *left,
	const void *right)
{
	const struct js_module_graph_entry *first;
	const struct js_module_graph_entry *second;

	/* The two entries the list holds. */
	first = *(const struct js_module_graph_entry *const *)left;
	second = *(const struct js_module_graph_entry *const *)right;

	/* The earlier one goes first. */
	if (first->order < second->order)
		return -1;
	if (first->order > second->order)
		return 1;

	/* No two modules have the same place. */
	return 0;
}

/*
 * Fails a module that waits and every module that waits for it (ECMAScript's
 * AsyncModuleExecutionRejected): the importers first, then its own promise.
 */
static int
module_graph_reject(
	struct js_module_graph *graph,
	struct js_module_graph_entry *entry,
	vm_value reason)
{
	struct js_module_graph_entry *parent;
	struct vm_heap *heap;
	size_t index;
	size_t mark;
	int status;

	/* One that ended or failed already keeps what it has. */
	if (entry->eval_state != MODULE_EVAL_ASYNC)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	heap = graph->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &reason);

	/* The reason is what each later importer is thrown. */
	entry->order = 0;
	entry->eval_state = MODULE_EVAL_FAILED;
	(void)module_graph_record(graph, entry, VM_THROWN, reason);

	/* The importers fail with the same reason. */
	for (index = 0; index < entry->parents.count; index++) {
		parent = *(struct js_module_graph_entry **)wb_vector_at(&entry->parents, index);
		status = module_graph_reject(graph, parent, reason);
		if (status != 0)
			return vm_pin_return(heap, mark, status);
	}

	/* What waits on its promise hears the reason. */
	if (entry->promise != NULL) {
		status = vm_promise_reject(graph->realm, vm_value_cell(entry->promise), reason);
		if (status != 0)
			return vm_pin_return(heap, mark, status);
	}

	/* Succeeded: the failure is recorded and told. */
	return vm_pin_return(heap, mark, 0);
}

/* Fulfills the promise of a module that ended, when one was made. */
static int
module_graph_settle(
	struct js_module_graph *graph,
	struct js_module_graph_entry *entry)
{
	int status;

	/* Nothing waits on a module no evaluation was asked of. */
	if (entry->promise == NULL)
		return 0;

	/* What waits on it goes on. */
	status = vm_promise_resolve(graph->realm, vm_value_cell(entry->promise), VM_VALUE_UNDEFINED);
	if (status != 0)
		return status;

	/* Succeeded: the promise is fulfilled. */
	return 0;
}

/* Makes the promise of a module's end, once, rooted while the graph has it. */
static int
module_graph_promise(
	struct js_module_graph *graph,
	struct js_module_graph_entry *entry)
{
	struct vm_heap *heap;
	vm_value promise;
	size_t mark;
	int status;

	/* Every evaluation asked of it waits on the same one. */
	if (entry->promise != NULL)
		return 0;

	/* A pending promise, held in a slot until it is rooted. */
	heap = graph->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &promise);
	status = vm_promise_new(graph->realm, NULL, &promise);
	if (status != 0)
		return vm_pin_return(heap, mark, status);
	entry->promise = vm_value_as_cell(promise);
	status = vm_heap_add_root(heap, &entry->promise);
	if (status != 0) {
		entry->promise = NULL;
		return vm_pin_return(heap, mark, status);
	}

	/* Succeeded: the entry has its promise. */
	return vm_pin_return(heap, mark, 0);
}

/* Records an entry's failure, with the exception it threw (kept for the next importer); returns the status. */
static int
module_graph_record(
	struct js_module_graph *graph,
	struct js_module_graph_entry *entry,
	int status,
	vm_value exception)
{
	entry->failure = status;

	/* Only a throw has an exception to keep, and the first one stays. */
	if (status != VM_THROWN || entry->error_cell != NULL)
		return status;

	/* A thrown cell is rooted; without the root the entry throws undefined. */
	entry->error = exception;
	if (vm_value_is_cell(entry->error)) {
		entry->error_cell = vm_value_as_cell(entry->error);
		if (vm_heap_add_root(graph->realm->heap, &entry->error_cell) != 0) {
			entry->error_cell = NULL;
			entry->error = VM_VALUE_UNDEFINED;
		}
	}
	return status;
}

/* Records an entry's failure with the exception the realm holds now; returns the status. */
static int
module_graph_fail(
	struct js_module_graph *graph,
	struct js_module_graph_entry *entry,
	int status)
{
	int recorded;

	/* The exception is read before the root is added, which collects nothing. */
	recorded = module_graph_record(graph, entry, status, graph->realm->exception);
	return recorded;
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

/* Gives the graph the host's way to keep it while it runs modules on its own, after an awaited one ends. */
int
js_module_graph_set_hold(
	struct js_module_graph *graph,
	js_module_hold hold)
{
	if (graph == NULL)
		return EINVAL;
	graph->hold = hold;
	return 0;
}

/* Whether a module of the graph is being evaluated now, on this thread's stack. */
int
js_module_graph_evaluating(
	const struct js_module_graph *graph)
{
	/* A graph never made, or one at rest, evaluates nothing. */
	if (graph == NULL || graph->evaluating == 0U)
		return 0;

	/* Succeeded: an evaluation is on the stack. */
	return 1;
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
