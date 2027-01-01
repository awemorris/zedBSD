/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * MutationObserver, MutationRecord and the registered observer lists.
 *
 * A node that is watched owns a list of registrations (node->observers):
 * which observer watches it, with which options, and whether the
 * registration is a transient one left behind on a node that was removed
 * from a watched subtree.  The node (through its list and registrations)
 * holds its observers strongly, so a page may drop every other reference to
 * an observer that still has work to do.  An observer holds its nodes only
 * weakly: its core (a C structure counted by the observer and by every
 * registration) names the lists that hold its registrations, and a list
 * removes itself from that count when its node is collected.  Nothing here
 * reads another cell when a cell is finalized, so the collector may finalize
 * the observer, the lists and the nodes in any order.
 *
 * A mutation finds its observers by walking the inclusive ancestors of the
 * changed node (a shadow root has no parent, so the walk stops there).  A
 * node nobody watches costs one pointer test per ancestor and allocates
 * nothing.  A record is a small cell that remembers what changed; the
 * script's MutationRecord object and its addedNodes and removedNodes lists
 * are made when the record is delivered or first read.
 *
 * Records wait in their observer until the microtask checkpoint, which
 * delivers them in the order the observers were created and then drops the
 * transient registrations of the delivered observers.
 */

#include "bind/internal.h"
#include "js/builtin.h"

#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The kinds of mutation a registration asks for (the members of the observe options). */
#define MUTATION_CHILD_LIST		0x01U
#define MUTATION_SUBTREE		0x02U
#define MUTATION_ATTRIBUTES		0x04U
#define MUTATION_ATTRIBUTE_OLD		0x08U
#define MUTATION_CHARACTER_DATA		0x10U
#define MUTATION_CHARACTER_OLD		0x20U

/* How many participants of one mutation are rooted without a heap allocation. */
#define MUTATION_STACK_ROOTS		12U

/* How many distinct observers one mutation is matched against without a heap allocation. */
#define MUTATION_STACK_MATCHES		8U

/* The creation order of the observers: one count for the process, so that it orders the observers of an agent whichever of its windows made them. */
static uint64_t mutation_priority_next;

/* What a record reports. */
enum mutation_record_kind {
	MUTATION_RECORD_ATTRIBUTES,
	MUTATION_RECORD_CHILD_LIST,
	MUTATION_RECORD_CHARACTER_DATA,
	/* A built custom element changed Documents: previous is the old Document and next the new one (the custom elements' observer only). */
	MUTATION_RECORD_ADOPTED,
	/* A node moved inside its Document's tree (the custom elements' observer only). */
	MUTATION_RECORD_MOVED,
	/* A call made a new tree of nodes: the target is its root (the custom elements' observer only). */
	MUTATION_RECORD_MADE,
	/*
	 * A form-associated custom element's form owner or disabledness may have changed: previous is the owner then (NULL for
	 * none) and next the element itself when it was disabled, NULL otherwise (the custom elements' observer only).
	 */
	MUTATION_RECORD_FORMS,
	/* The form of a form-associated custom element was reset (the custom elements' observer only). */
	MUTATION_RECORD_RESET
};

/* Which form-associated custom elements of a tree a walk records. */
enum mutation_forms_mode {
	/* Every one, those in shadow trees too. */
	MUTATION_FORMS_ALL,
	/* Those of the tree itself that name their form with a form attribute. */
	MUTATION_FORMS_NAMED
};

/* Which registrations of one observer a purge removes from a list. */
enum mutation_purge {
	MUTATION_PURGE_ALL,
	MUTATION_PURGE_TRANSIENT,
	MUTATION_PURGE_SOURCE
};

/*
 * The unpublished options of one observe call.  The attribute filter is a
 * private copy that the caller keeps rooted until the registration owns it.
 */
struct mutation_settings {
	unsigned options;
	struct vm_cell *attribute_filter;
};

/*
 * What an observer and its registrations share, as C memory.
 *
 * The observer and every registration hold one reference each, so the core
 * outlives whichever of them is finalized last, in whatever order.  observer
 * is NULL once the observer was finalized.  lists names (without owning)
 * every list that holds a registration of this observer, once for each
 * registration, so disconnect can find them.  next_id numbers the
 * registrations, so a registration is named without a pointer.
 */
struct mutation_core {
	size_t references;
	struct mutation_observer *observer;
	struct wb_vector lists;
	size_t transient_count;
	uint32_t next_id;
};

/*
 * One MutationObserver: its callback, the records waiting for delivery and
 * the place it was made in the creation order of its window.
 *
 * It is kept alive by the registrations of the nodes it watches and, while
 * it has records or transient registrations to settle, by its window's
 * pending list.
 *
 * incumbent is the realm of the script that made it (NULL for none), the
 * incumbent while its callback runs.
 */
struct mutation_observer {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	struct vm_object *wrapper;
	vm_value callback;
	/* The anchor of the window the observer was made in. */
	struct vm_object *owner_global;
	struct wb_vector records;
	struct mutation_core *core;
	uint64_t priority;
	int pending;
	struct vm_realm *incumbent;
	int custom;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct mutation_observer, cell) == offsetof(struct vm_native, cell),
	       "mutation_observer cell matches vm_native");
_Static_assert(offsetof(struct mutation_observer, native_object) == offsetof(struct vm_native, object),
	       "mutation_observer native_object matches vm_native");
#endif

/*
 * What the windows of one agent (the frames that share a heap and its queue of microtasks) share for their
 * observers, as the DOM standard keeps it for the surrounding agent.  It is C memory counted by the windows
 * that use it; every window's trace marks the cells it lists.
 */
struct bind_mutation_agent {
	unsigned references;
	/* The observers that hold records or transient registrations to settle at the next notification (cells of observers of any window of the agent). */
	struct wb_vector pending;
	/* The observers being served by the running notification, so records a callback adds to an observer not among them wait for the next one. */
	struct wb_vector notifying;
	/* The slots signalled since the notification last ran (cells of slot elements), and the ones the running notification fires slotchange at. */
	struct wb_vector slot_signals;
	struct wb_vector slot_firing;
	/* Whether the notification is queued (HTML's mutation observer microtask queued), the count of drops of the queue then, and the realm it runs in. */
	int queued;
	uint64_t generation;
	struct vm_realm *queued_in;
	/* The window that made the storage (the top-level one when frames share it), whose realm takes the notification so that retiring a frame keeps its place among the microtasks; NULL once it lets go. */
	struct bind_window *home;
};

/*
 * One registration of an observer on a node.
 *
 * A transient registration has the options of the registration it came from
 * (source_id), and lasts until the observer's next delivery.
 */
struct mutation_registration {
	struct mutation_core *core;
	struct vm_cell *filter;
	uint32_t id;
	uint32_t source_id;
	unsigned options;
	int transient;
};

/*
 * The registrations on one node.  The node holds it, and it holds the node
 * back, so the pair is collected together.
 */
struct mutation_list {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	struct dom_node *node;
	struct wb_vector entries;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct mutation_list, cell) == offsetof(struct vm_native, cell),
	       "mutation_list cell matches vm_native");
_Static_assert(offsetof(struct mutation_list, native_object) == offsetof(struct vm_native, object),
	       "mutation_list native_object matches vm_native");
#endif

/*
 * A child-list change as the custom elements' observers see it: its nodes, and whether it concerns the observer
 * it was last asked for (observer NULL: not asked yet).
 */
struct mutation_custom_check {
	struct dom_node *const *added;
	size_t added_count;
	struct dom_node *const *removed;
	size_t removed_count;
	struct mutation_observer *observer;
	int concerns;
	/* The change is half of a move, which the custom elements' observer hears of on its own. */
	int moving;
	/* The node is new and the parser's: the custom elements' observer has nothing to do, as the parser connects it. */
	int fresh;
};

/* The nodes one side of a childList record names: none, one (kept inline) or many. */
struct mutation_nodes {
	size_t count;
	struct dom_node *one;
	struct dom_node **many;
};

/*
 * What one mutation changed, for one observer.
 *
 * The script's object for it and its node lists are made when they are
 * first needed; until then it is this small cell in its observer's queue.
 */
struct mutation_record {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	int kind;
	int ns;
	int old_wanted;
	struct dom_node *target;
	struct mutation_nodes added;
	struct mutation_nodes removed;
	struct dom_node *previous;
	struct dom_node *next;
	struct vm_string *name;
	struct vm_string *namespace_uri;
	struct vm_string *old_value;
	struct vm_object *added_list;
	struct vm_object *removed_list;
	/* The anchor of the window whose realm the record's object was made in, where its lists are made too. */
	struct vm_object *global;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct mutation_record, cell) == offsetof(struct vm_native, cell),
	       "mutation_record cell matches vm_native");
_Static_assert(offsetof(struct mutation_record, native_object) == offsetof(struct vm_native, object),
	       "mutation_record native_object matches vm_native");
#endif

/* One observer a mutation reaches, and whether any of its registrations asks for the old value. */
struct mutation_match {
	struct mutation_observer *observer;
	int old_value;
};

/* The observers one mutation reaches, in the order the registrations were met. */
struct mutation_matches {
	struct mutation_match small[MUTATION_STACK_MATCHES];
	struct mutation_match *items;
	size_t count;
	size_t capacity;
};

/* The trace and finalize functions the cell types name (a constant table needs them declared first). */
static void mutation_observer_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void mutation_list_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static void mutation_record_trace(struct vm_visitor *visitor, struct vm_cell *cell);
#if VM_HEAP_NEW
static void mutation_observer_finalize_native(struct vm_heap *heap, struct vm_native *native);
static void mutation_list_finalize_native(struct vm_heap *heap, struct vm_native *native);
static void mutation_record_finalize_native(struct vm_heap *heap, struct vm_native *native);
#else
static void mutation_observer_finalize(struct vm_heap *heap, struct vm_cell *cell);
static void mutation_list_finalize(struct vm_heap *heap, struct vm_cell *cell);
static void mutation_record_finalize(struct vm_heap *heap, struct vm_cell *cell);
#endif

#if VM_HEAP_NEW
/* Shared native body class of observers: keeps callback, records and window, and never moves because the observer's C core keeps its address. */
static const struct vm_native_class mutation_observer_class = {
	{ "mutation-observer", mutation_observer_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	mutation_observer_finalize_native,
	NULL,
	0U
};

/* Shared native body class of a node's registrations: keeps observers and node, and never moves because an observer's C core lists their addresses. */
static const struct vm_native_class mutation_list_class = {
	{ "mutation-list", mutation_list_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	mutation_list_finalize_native,
	NULL,
	0U
};

/* Shared native body class of a record: keeps the nodes and strings it reports until delivered or collected. */
static const struct vm_native_class mutation_record_class = {
	{ "mutation-record", mutation_record_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	mutation_record_finalize_native,
	NULL,
	0U
};
#else
/* Observers keep their callback, records and window through this payload of their object (made old and never moved: the observer's C core keeps its address). */
static const struct vm_cell_type mutation_observer_type = {
	"mutation-observer", mutation_observer_trace, mutation_observer_finalize, VM_CELL_PRETENURE
};

/* A node's registrations keep the observers they name and the node they belong to (made old and never moved: an observer's C core lists their addresses). */
static const struct vm_cell_type mutation_list_type = {
	"mutation-list", mutation_list_trace, mutation_list_finalize, VM_CELL_PRETENURE
};

/* A record keeps the nodes and strings it reports until it is delivered or collected. */
static const struct vm_cell_type mutation_record_type = {
	"mutation-record", mutation_record_trace, mutation_record_finalize, VM_CELL_FIXED
};
#endif

/* Only the object an observer's constructor made carries this operation identity. */
static const struct vm_native_operations mutation_observer_native = {
	NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

/* Only the object a record was published as carries this operation identity. */
static const struct vm_native_operations mutation_record_native = {
	NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

static int mutation_observer_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mutation_observer_observe(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mutation_observer_disconnect(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mutation_observer_take_records(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mutation_record_type_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mutation_record_target_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mutation_record_added_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mutation_record_removed_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mutation_record_previous_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mutation_record_next_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mutation_record_name_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mutation_record_namespace_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mutation_record_old_value_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/* The methods of every MutationObserver, which hold no per-observer state of their own. */
static const struct bind_operation mutation_observer_operations[] = {
	{ "observe", 1, mutation_observer_observe },
	{ "disconnect", 0, mutation_observer_disconnect },
	{ "takeRecords", 0, mutation_observer_take_records },
	{ NULL, 0, NULL }
};

/* A MutationObserver's callback is its one constructor argument; observing starts only with observe. */
const struct bind_interface bind_mutation_observer_interface = {
	"MutationObserver", BIND_NO_PARENT, 1, mutation_observer_construct, NULL, mutation_observer_operations, NULL
};

/* The nine members every record has; the ones a kind of mutation does not use read as null or empty. */
static const struct bind_attribute mutation_record_attributes[] = {
	{ "type", mutation_record_type_get, NULL },
	{ "target", mutation_record_target_get, NULL },
	{ "addedNodes", mutation_record_added_get, NULL },
	{ "removedNodes", mutation_record_removed_get, NULL },
	{ "previousSibling", mutation_record_previous_get, NULL },
	{ "nextSibling", mutation_record_next_get, NULL },
	{ "attributeName", mutation_record_name_get, NULL },
	{ "attributeNamespace", mutation_record_namespace_get, NULL },
	{ "oldValue", mutation_record_old_value_get, NULL },
	{ NULL, NULL, NULL }
};

/* A record is only made by a mutation, so the interface has no constructor. */
const struct bind_interface bind_mutation_record_interface = {
	"MutationRecord", BIND_NO_PARENT, 0, NULL, mutation_record_attributes, NULL, NULL
};

static void mutation_core_release(struct mutation_core *core);
static void mutation_core_unlist(struct mutation_core *core, struct mutation_list *list);
static void mutation_registration_drop(struct mutation_list *list, struct mutation_registration *registration);
static void mutation_list_remove(struct mutation_list *list, size_t index);
static void mutation_list_purge(struct mutation_list *list, struct mutation_core *core, int mode, uint32_t source_id);
static int mutation_list_attach(struct dom_node *node, struct mutation_list **list);
static int mutation_list_add(struct vm_heap *heap, struct mutation_list *list, struct mutation_core *core, unsigned options, struct vm_cell *filter, uint32_t id, int transient, uint32_t source_id);
static int mutation_purge_core(struct mutation_core *core, int mode, uint32_t source_id);
static struct bind_window *mutation_owner_window(struct mutation_observer *observer);
static struct bind_window *mutation_callback_window(struct mutation_observer *observer, struct bind_window *owner);
static int mutation_pending_add(struct bind_window *window, struct mutation_observer *observer);
static int mutation_matches_add(struct mutation_matches *matches, struct mutation_observer *observer, int old_value);
static void mutation_matches_release(struct mutation_matches *matches);
static int mutation_observed(struct dom_node *node);
static int mutation_custom_skips(struct mutation_observer *observer, struct mutation_custom_check *check);
static int mutation_custom_tree(struct dom_node *root, struct mutation_observer *observer);
static int mutation_registry_tree(struct dom_node *root);
static int mutation_character_matches(struct dom_node *node, struct mutation_matches *matches);
static int mutation_transient_add(struct dom_node *node, const struct mutation_registration *source);
static int mutation_record_create(struct vm_heap *heap, int kind, struct dom_node *target, struct mutation_record **record);
static int mutation_nodes_set(struct mutation_nodes *nodes, struct dom_node *const *source, size_t count);
static struct dom_node *const *mutation_nodes_array(const struct mutation_nodes *nodes);
static int mutation_record_publish(struct mutation_observer *observer, struct bind_window *owner, struct mutation_record *record);
static int mutation_record_of(struct vm_realm *realm, vm_value receiver, struct mutation_record **record);
static int mutation_observer_of(struct vm_realm *realm, vm_value receiver, struct mutation_observer **observer);
static struct bind_window *mutation_window_for(struct vm_realm *realm, struct dom_node *node);
static int mutation_forms_watched(const struct bind_window *window);
static int mutation_forms_element(const struct dom_node *node);
static int mutation_forms_record(struct bind_window *window, struct dom_element *element, int kind);
static int mutation_forms_tree(struct bind_window *window, struct dom_node *root, int mode);
static struct dom_node *mutation_tree_following(const struct dom_node *node, const struct dom_node *root);
static int mutation_tree_has_id(const struct dom_node *root);
static int mutation_record_list(struct vm_realm *realm, struct mutation_record *record, int removed, vm_value *result);
static int mutation_observe(struct mutation_observer *observer, struct dom_node *node, const struct mutation_settings *settings);
static int mutation_options(struct vm_realm *realm, vm_value options, struct mutation_settings *settings, vm_value *filter);
static int mutation_boolean(struct vm_realm *realm, vm_value options, const char *name, int *present, int *enabled);
static int mutation_filter(struct vm_realm *realm, vm_value source, vm_value *filter);
static int mutation_compare_priority(const void *left, const void *right);
static int mutation_notify(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int mutation_notify_queue(struct bind_window *window);
static int mutation_fire_slots(struct bind_mutation_agent *agent);
static struct bind_mutation_agent *mutation_agent_of(struct bind_window *window);
static int mutation_reactions(struct vm_realm *realm, void *context, int deferred);
static int mutation_agent_requeue(struct bind_mutation_agent *agent);

/*
 * Marks the observers and slots the window's agent is holding for the notification, and the window's own cells.
 */
void
bind_mutation_trace(
	struct vm_heap *heap,
	struct bind_window *window)
{
	struct bind_mutation_agent *agent;
	struct vm_cell **pending;
	size_t index;

	/* Each pending observer keeps its callback and records until the notification delivers them; every window of the agent marks them. */
	agent = window->mutation_agent;
	if (agent != NULL) {
		pending = agent->pending.items;
		for (index = 0; index < agent->pending.count; index++)
			vm_heap_visit(heap, &pending[index]);

		/* The observers being served stay reachable until their turn is over. */
		pending = agent->notifying.items;
		for (index = 0; index < agent->notifying.count; index++)
			vm_heap_visit(heap, &pending[index]);

		/* The signalled slots stay reachable until their slotchange is fired. */
		pending = agent->slot_signals.items;
		for (index = 0; index < agent->slot_signals.count; index++)
			vm_heap_visit(heap, &pending[index]);
		pending = agent->slot_firing.items;
		for (index = 0; index < agent->slot_firing.count; index++)
			vm_heap_visit(heap, &pending[index]);
	}
	vm_heap_visit(heap, &window->mutation_notify);
	vm_heap_visit(heap, &window->custom_observer);
	vm_heap_visit(heap, &window->custom_names);
	vm_heap_visit(heap, &window->custom_parse_hook);

	/* Succeeded: the pending observers are reachable. */
	return;
}

/*
 * Drops the records and transient registrations of a retired window's observers, and its signalled slots; the
 * other windows of the agent keep theirs.
 */
void
bind_mutation_disconnect(
	struct bind_window *window)
{
	struct bind_mutation_agent *agent;
	struct mutation_observer *observer;
	struct bind_window *owner;
	struct dom_element *slot;
	struct vm_cell **items;
	size_t index;
	size_t kept;

	agent = window->mutation_agent;
	if (agent == NULL)
		return;

	/* A saved observer object stays usable, but nothing it holds is delivered any more. */
	items = agent->pending.items;
	kept = 0;
	for (index = 0; index < agent->pending.count; index++) {
		observer = (struct mutation_observer *)items[index];
		if (!vm_same_object_at(observer->owner_global, window->realm->anchor)) {
			items[kept++] = items[index];
			continue;
		}
		wb_vector_clear(&observer->records);
		mutation_purge_core(observer->core, MUTATION_PURGE_TRANSIENT, 0);
		observer->pending = 0;
	}
	agent->pending.count = kept;

	/* The observers a running notification serves lose their records too, and it passes over them (the list stays as it is). */
	items = agent->notifying.items;
	for (index = 0; index < agent->notifying.count; index++) {
		observer = (struct mutation_observer *)items[index];
		if (!vm_same_object_at(observer->owner_global, window->realm->anchor))
			continue;
		wb_vector_clear(&observer->records);
		mutation_purge_core(observer->core, MUTATION_PURGE_TRANSIENT, 0);
		observer->pending = 0;
	}

	/* No slot of the window's documents gets its slotchange any more. */
	items = agent->slot_signals.items;
	kept = 0;
	for (index = 0; index < agent->slot_signals.count; index++) {
		slot = (struct dom_element *)items[index];
		owner = bind_document_window(slot->node.document);
		if (owner != NULL && owner != window)
			items[kept++] = items[index];
	}
	agent->slot_signals.count = kept;

	/* A notification queued in the window's realm was dropped with its microtasks: another window of the agent queues it. */
	if (agent->queued && agent->queued_in == window->realm) {
		agent->queued = 0;
		agent->queued_in = NULL;
		(void)mutation_agent_requeue(agent);
	}

	/* Succeeded: no observer of the window waits for a notification. */
	return;
}

/*
 * Lets go of the window's share of its agent's storage, without reading any cell; the last window frees it.
 */
void
bind_mutation_release(
	struct bind_window *window)
{
	struct bind_mutation_agent *agent;

	agent = window->mutation_agent;
	if (agent == NULL)
		return;
	window->mutation_agent = NULL;
	if (agent->home == window)
		agent->home = NULL;
	if (agent->queued_in == window->realm) {
		agent->queued = 0;
		agent->queued_in = NULL;
	}
	agent->references--;
	if (agent->references != 0U)
		return;

	/* The listed cells may already be finalized, so only the vectors go. */
	wb_vector_release(&agent->pending);
	wb_vector_release(&agent->notifying);
	wb_vector_release(&agent->slot_signals);
	wb_vector_release(&agent->slot_firing);
	free(agent);

	/* Succeeded: the window owns no observer storage. */
	return;
}

/*
 * Reports the storage the window's agent shares for its observers, made when the agent's first window needs it:
 * a frame shares the one of its top-level window when that is of the same heap.  NULL when memory runs out.  It
 * makes no VM cell.
 */
static struct bind_mutation_agent *
mutation_agent_of(
	struct bind_window *window)
{
	struct bind_mutation_agent *agent;
	struct bind_window *top;

	if (window->mutation_agent != NULL)
		return window->mutation_agent;

	/* The top-level window's, when it still has its host. */
	agent = NULL;
	if (window->top_global != NULL && vm_value_is_cell(vm_object_now(window->top_global)->internal)) {
		top = bind_window_of((struct vm_realm *)vm_value_as_cell(vm_object_now(window->top_global)->internal));
		if (top != NULL && top != window && top->realm->heap == window->realm->heap)
			agent = mutation_agent_of(top);
	}

	/* Else the window's own. */
	if (agent == NULL) {
		agent = calloc(1, sizeof(*agent));
		if (agent == NULL)
			return NULL;
		wb_vector_init(&agent->pending, sizeof(struct vm_cell *));
		wb_vector_init(&agent->notifying, sizeof(struct vm_cell *));
		wb_vector_init(&agent->slot_signals, sizeof(struct vm_cell *));
		wb_vector_init(&agent->slot_firing, sizeof(struct vm_cell *));
		agent->home = window;
	}
	vm_heap_set_reactions(window->realm->heap, mutation_reactions, NULL);

	/* Succeeded: the window counts in the agent's storage. */
	agent->references++;
	window->mutation_agent = agent;
	return agent;
}

/*
 * Queues the records of one attribute change for the observers that watch the element.
 *
 * The strings are lent by the caller, which has not allocated since it made them.
 */
int
bind_mutation_attribute(
	struct dom_document *document,
	struct dom_element *element,
	struct vm_string *name,
	int ns,
	struct vm_string *namespace_uri,
	struct vm_string *old_value)
{
	struct mutation_matches matches;
	struct mutation_registration *registrations;
	struct mutation_observer *observer;
	struct mutation_observer *custom;
	struct mutation_record *record;
	struct mutation_list *list;
	struct bind_window *owner;
	struct bind_window *window;
	struct dom_node *ancestor;
	struct vm_string *filter_name;
	struct vm_object *filter;
	struct vm_heap *heap;
	struct vm_cell *roots[4];
	size_t index;
	size_t position;
	unsigned registered;
	unsigned slot;
	int allowed;
	int same;
	int status;

	/* A built custom element's change of a name a definition observes reaches the custom elements' observer, wherever the element is. */
	custom = NULL;
	window = bind_document_window(document);
	if (element->custom_state == DOM_CUSTOM_BUILT && window != NULL && !window->detached && window->custom_observer != NULL) {
		custom = (struct mutation_observer *)window->custom_observer;
		if (window->custom_names != NULL) {
			filter = vm_object_of(vm_value_cell(window->custom_names));
			allowed = 0;
			for (position = 0; position < filter->length && !allowed; position++)
				allowed = vm_string_equal((struct vm_string *)vm_value_as_cell(vm_object_elements(filter)[position]), name);
			if (!allowed)
				custom = NULL;
		}
	}

	/* The common case watches nothing: no ancestor has a list, and nothing is allocated. */
	status = mutation_observed(&element->node);
	if (!status && custom == NULL)
		return 0;

	/* Meet the registrations of the element and of the ancestors that watch their subtree. */
	matches.items = matches.small;
	matches.count = 0;
	matches.capacity = MUTATION_STACK_MATCHES;
	status = 0;
	if (custom != NULL)
		status = mutation_matches_add(&matches, custom, 1);
	for (ancestor = &element->node;
	     ancestor != NULL && status == 0;
	     ancestor = ancestor->parent) {
		list = (struct mutation_list *)ancestor->observers;
		if (list == NULL)
			continue;
		registrations = list->entries.items;
		for (index = 0; index < list->entries.count && status == 0; index++) {
			/* Only registrations of attribute changes see this change. */
			if ((registrations[index].options & MUTATION_ATTRIBUTES) == 0U)
				continue;

			/* An ancestor's registration needs the subtree option. */
			if (ancestor != &element->node &&
			    (registrations[index].options & MUTATION_SUBTREE) == 0U)
				continue;

			/* A filter names attributes of no namespace, with exact names; an empty one watches none. */
			if (registrations[index].filter != NULL) {
				if (ns != DOM_NS_NONE)
					continue;
				filter = vm_object_of(vm_value_cell(registrations[index].filter));
				allowed = 0;
				for (position = 0; position < filter->length; position++) {
					filter_name = (struct vm_string *)vm_value_as_cell(vm_object_elements(filter)[position]);
					same = vm_string_equal(filter_name, name);
					if (same) {
						allowed = 1;
						break;
					}
				}
				if (!allowed)
					continue;
			}

			/* The observer of a live registration is alive; the same observer is met once. */
			observer = registrations[index].core->observer;
			if (observer == NULL)
				continue;
			status = mutation_matches_add(&matches, observer, (registrations[index].options & MUTATION_ATTRIBUTE_OLD) != 0U);
		}
	}

	/* Nobody asked for this change: nothing to build. */
	if (status != 0 || matches.count == 0) {
		mutation_matches_release(&matches);
		return status;
	}

	/* The element and the lent strings stay alive while the records are allocated. */
	heap = document->heap;
	roots[0] = &element->node.cell;
	roots[1] = &name->cell;
	roots[2] = NULL;
	if (old_value != NULL)
		roots[2] = &old_value->cell;
	roots[3] = NULL;
	if (namespace_uri != NULL)
		roots[3] = &namespace_uri->cell;
	registered = 0;
	status = 0;
	for (slot = 0; slot < 4U; slot++) {
		status = vm_heap_add_root(heap, &roots[slot]);
		if (status != 0)
			break;
		registered++;
	}

	/* One record per observer, each with its own wish for the old value. */
	for (index = 0; index < matches.count && status == 0; index++) {
		observer = matches.items[index].observer;
		owner = mutation_owner_window(observer);
		if (owner == NULL)
			continue;
		status = mutation_record_create(owner->realm->heap, MUTATION_RECORD_ATTRIBUTES, &element->node, &record);
		if (status != 0)
			break;
		record->ns = ns;
		record->name = name;
		record->namespace_uri = namespace_uri;
		record->old_value = old_value;
		record->old_wanted = matches.items[index].old_value;
		status = mutation_record_publish(observer, owner, record);
	}

	/* The temporary roots end after the last record owns what it reports. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(heap, &roots[registered]);
	}
	mutation_matches_release(&matches);

	/* A failure keeps its precise status; the change itself is already committed. */
	if (status != 0)
		return status;

	/* Succeeded: every interested observer holds a record of the change. */
	return 0;
}

/*
 * Makes an observer the one that serves the custom elements of its window, for the
 * names of an array of strings (null or undefined for every name).  The array is the
 * prelude's own, read by index: no iterator or getter of the page runs.
 */
int
bind_mutation_custom(
	struct vm_realm *realm,
	vm_value value,
	vm_value names)
{
	struct mutation_observer *observer;
	struct bind_window *window;
	vm_value source;
	vm_value array;
	vm_value member;
	uint32_t index;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &array);
	vm_pin_argument(realm->heap, &names);
	vm_pin_local(realm->heap, &source);
	array = VM_VALUE_EMPTY;
	source = VM_VALUE_EMPTY;

	/* Only a MutationObserver of a window that still takes records. */
	status = mutation_observer_of(realm, value, &observer);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	window = mutation_owner_window(observer);
	if (window == NULL)
		return vm_pin_return(realm->heap, mark, 0);

	/* The names are a dense array of strings, or nothing. */
	if (names != VM_VALUE_NULL && names != VM_VALUE_UNDEFINED) {
		if (!vm_value_is_object(names)) {
			status = vm_throw_type_error(realm, "The custom element attribute names are not an array.");
			return vm_pin_return(realm->heap, mark, status);
		}
		source = vm_value_cell(vm_object_of(names));
		if ((vm_object_of(source)->flags & VM_OBJECT_ARRAY) == 0) {
			status = vm_throw_type_error(realm, "The custom element attribute names are not an array.");
			return vm_pin_return(realm->heap, mark, status);
		}
	}

	/* The names are copied (as observe copies attributeFilter), each checked to be a string. */
	status = 0;
	if (source != VM_VALUE_EMPTY) {
		status = js_builtin_array(realm, NULL, 0, &array);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		for (index = 0; index < vm_object_of(source)->length; index++) {
			member = index < vm_object_of(source)->element_capacity ? vm_object_elements(vm_object_of(source))[index] : VM_VALUE_EMPTY;
			if (member == VM_VALUE_EMPTY || !vm_value_is_string(member)) {
				status = vm_throw_type_error(realm, "A custom element attribute name is not a string.");
				return vm_pin_return(realm->heap, mark, status);
			}
			if (index > INT32_MAX)
				return vm_pin_return(realm->heap, mark, EOVERFLOW);
			status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32((int32_t)index), member, VM_PROPERTY_DEFAULT);
			if (status != 0)
				return vm_pin_return(realm->heap, mark, status);
		}
	}

	/* The window's custom elements report to the observer only once the copy is whole. */
	window->custom_observer = &observer->cell;
	observer->custom = 1;
	window->custom_names = NULL;
	if (array != VM_VALUE_EMPTY)
		window->custom_names = &vm_object_of(array)->cell;

	/* Succeeded: the window's custom elements report to the observer. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Builds a custom element for the page's parser as it reads it (the HTML
 * Standard's creating an element for a token, of a defined name): MAKE has
 * the prelude build the element of a name before its attributes are put on,
 * ATTRIBUTES tells it of them, and CONNECT that the element is in the tree.
 * The microtasks run around the constructor, as HTML's checkpoints do when no
 * script runs; only the last one, after the token, lets the host start other
 * work.  MAKE is given the registry the element is built by (NULL: the
 * window's global one).
 */
int
bind_custom_parsed(
	struct vm_cover cover,
	struct dom_document *document,
	int step,
	struct vm_string *name,
	struct vm_object *registry,
	struct dom_element **element)
{
	struct bind_window *window;
	struct vm_realm *realm;
	struct vm_heap *heap;
	struct vm_cell *realm_root;
	struct dom_node *made;
	vm_value arguments[3];
	vm_value returned;
	size_t mark;
	int registered;
	int status;

	/* Only the page's window, once it has definitions and the prelude's function. */
	window = document->view;
	if (window == NULL || window->detached || window->custom_observer == NULL || window->custom_parse_hook == NULL)
		return 0;
	realm = window->realm;
	heap = realm->heap;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(heap);
	arguments[0] = vm_value_int32(step);
	arguments[1] = VM_VALUE_UNDEFINED;
	arguments[2] = VM_VALUE_UNDEFINED;
	returned = VM_VALUE_UNDEFINED;
	vm_pin_local_values(heap, arguments, 3U);
	vm_pin_local(heap, &returned);
	if (step == DOM_CUSTOM_PARSE_MAKE) {
		arguments[1] = vm_value_cell(&name->cell);
		if (registry != NULL)
			arguments[2] = vm_value_cell(registry);
	} else {
		status = bind_wrap(window, &(*element)->node, &arguments[1]);
		if (status != 0)
			return vm_pin_return(heap, mark, status);
	}

	/* A script may retire a frame while its parser is here; its realm keeps the Window record. */
	realm_root = NULL;
	registered = 0;
	status = 0;
	if (realm->managed) {
		realm_root = &realm->cell;
		status = vm_heap_add_root(heap, &realm_root);
		registered = status == 0;
	}

	/* The microtasks queued before run first, then the prelude, its constructor counted so that it writes nothing. */
	if (status == 0 && step == DOM_CUSTOM_PARSE_MAKE)
		status = bind_microtasks_covered(cover, window);
	if (status == 0 && !window->detached) {
		if (step != DOM_CUSTOM_PARSE_CONNECT)
			window->custom_parsing++;
		status = vm_call(realm, vm_value_cell(window->custom_parse_hook), VM_VALUE_UNDEFINED, arguments, 3, &returned);
		if (step != DOM_CUSTOM_PARSE_CONNECT)
			window->custom_parsing--;
		if (status != 0)
			status = bind_callback_status(window, status, "a custom element");
	}

	/* The element the prelude built, then the microtasks of the step. */
	made = NULL;
	if (status == 0 && step == DOM_CUSTOM_PARSE_MAKE)
		made = bind_node_of(returned);
	if (made != NULL && made->type == DOM_ELEMENT) {
		*element = (struct dom_element *)made;
		status = bind_microtasks_covered(cover, window);
	}
	if (status == 0 && step == DOM_CUSTOM_PARSE_ATTRIBUTES)
		status = bind_microtasks_covered(cover, window);
	if (status == 0 && step == DOM_CUSTOM_PARSE_CONNECT)
		status = bind_checkpoint_covered(cover, window);
	if (registered)
		vm_heap_remove_root(heap, &realm_root);
	if (status != 0)
		return vm_pin_return(heap, mark, status);

	/* Succeeded: the step is done. */
	return vm_pin_return(heap, mark, 0);
}

/*
 * Tells the custom elements' observers of the windows of the Document a node
 * left and of the one it is in now of each built custom element of its
 * shadow-including subtree, and of each element that holds a registry of its
 * own, one record each, in tree order (the adopting steps).  A window whose
 * registry did not build an element runs nothing for it.
 */
int
bind_mutation_adopted(
	struct dom_document *origin,
	struct dom_node *node)
{
	struct bind_window *windows[2];
	struct mutation_observer *observer;
	struct mutation_record *record;
	struct bind_window *owner;
	struct dom_node *walk;
	struct vm_cell *roots[2];
	unsigned index;
	unsigned registered;
	int status;

	/* Only a window with a definition watches, and only a change of Documents is an adoption. */
	if (origin == node->document)
		return 0;
	windows[0] = bind_document_window(origin);
	windows[1] = bind_document_window(node->document);
	for (index = 0; index < 2U; index++) {
		if (windows[index] != NULL && (windows[index]->detached || windows[index]->custom_observer == NULL))
			windows[index] = NULL;
	}
	if (windows[1] == windows[0])
		windows[1] = NULL;
	if (windows[0] == NULL && windows[1] == NULL)
		return 0;

	/* The old Document and the subtree stay alive while the records are allocated. */
	roots[0] = &origin->node.cell;
	roots[1] = &node->cell;
	registered = 0;
	status = 0;
	for (index = 0; index < 2U && status == 0; index++) {
		status = vm_heap_add_root(origin->heap, &roots[index]);
		if (status == 0)
			registered++;
	}

	/* The target is the element, the siblings are the old and the new Document. */
	for (walk = node; walk != NULL && status == 0; walk = dom_shadow_following(walk, node)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		if (((struct dom_element *)walk)->custom_state != DOM_CUSTOM_BUILT && (walk->flags & DOM_NODE_REGISTRY_OWN) == 0U)
			continue;
		for (index = 0; index < 2U && status == 0; index++) {
			if (windows[index] == NULL)
				continue;
			observer = (struct mutation_observer *)windows[index]->custom_observer;
			owner = mutation_owner_window(observer);
			if (owner == NULL)
				continue;
			status = mutation_record_create(owner->realm->heap, MUTATION_RECORD_ADOPTED, walk, &record);
			if (status != 0)
				break;
			record->previous = &origin->node;
			record->next = &walk->document->node;
			status = mutation_record_publish(observer, owner, record);
		}
	}

	/* The temporary roots end after the last record owns what it reports. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(origin->heap, &roots[registered]);
	}
	return status;
}

/*
 * Queues a record of a node that moved inside its Document for the custom
 * elements' observer of its window, when a definition may concern an element
 * in the moved tree.
 */
int
bind_mutation_moved(
	struct dom_node *node)
{
	struct bind_window *window;
	struct mutation_observer *observer;
	struct mutation_record *record;
	struct bind_window *owner;
	struct vm_cell *root;
	int concerns;
	int status;

	/* Only a window with a definition watches. */
	window = bind_document_window(node->document);
	if (window == NULL || window->detached || window->custom_observer == NULL)
		return 0;
	observer = (struct mutation_observer *)window->custom_observer;
	if (node->type != DOM_ELEMENT)
		return 0;
	concerns = mutation_custom_tree(node, observer);
	if (!concerns)
		return 0;
	owner = mutation_owner_window(observer);
	if (owner == NULL)
		return 0;

	/* The moved tree stays alive while the record is made. */
	root = &node->cell;
	status = vm_heap_add_root(node->document->heap, &root);
	if (status != 0)
		return status;
	status = mutation_record_create(owner->realm->heap, MUTATION_RECORD_MOVED, node, &record);
	if (status == 0)
		status = mutation_record_publish(observer, owner, record);
	vm_heap_remove_root(node->document->heap, &root);
	if (status != 0)
		return status;

	/* A move reports no child-list change of its own, so the moved form-associated elements are recorded here. */
	if (window->custom_forms) {
		status = mutation_forms_tree(window, node, MUTATION_FORMS_ALL);
		if (status != 0)
			return status;
	}

	/* Succeeded: the observer hears of the move. */
	return 0;
}

/*
 * Queues a record of a tree a call has just made (a copy or a parsed
 * fragment) for the custom elements' observer of its window, when a
 * definition may concern an element in it, so that they are built before the
 * call returns.  A tree of a template's inert contents is left as it is, and
 * so is one of another Document, unless a node in it holds a custom element
 * registry of its own: that tree goes to the observer of caller, the window
 * whose call made it, when its own window has none.
 */
int
bind_mutation_made(
	struct bind_window *caller,
	struct dom_node *root)
{
	struct bind_window *window;
	struct mutation_observer *observer;
	struct mutation_record *record;
	struct bind_window *owner;
	struct vm_cell *held;
	int concerns;
	int inert;
	int owns;
	int status;

	/* Only a window with a definition or a scoped registry watches, and its own Document's trees, or those with registries of their own. */
	window = bind_document_window(root->document);
	if (window == NULL || window->detached || window->custom_observer == NULL || root->document != window->document) {
		window = caller;
		if (window == NULL || window->detached || window->custom_observer == NULL)
			return 0;
		owns = mutation_registry_tree(root);
		if (!owns)
			return 0;
	}
	inert = bind_template_inert(root);
	if (inert)
		return 0;

	/* Only a tree a definition may concern is reported. */
	observer = (struct mutation_observer *)window->custom_observer;
	concerns = mutation_custom_tree(root, observer);
	if (!concerns)
		return 0;
	owner = mutation_owner_window(observer);
	if (owner == NULL)
		return 0;

	/* The new tree stays alive while the record is made. */
	held = &root->cell;
	status = vm_heap_add_root(root->document->heap, &held);
	if (status != 0)
		return status;
	status = mutation_record_create(owner->realm->heap, MUTATION_RECORD_MADE, root, &record);
	if (status == 0)
		status = mutation_record_publish(observer, owner, record);
	vm_heap_remove_root(root->document->heap, &held);
	if (status != 0)
		return status;

	/* Succeeded: the observer builds the elements. */
	return 0;
}

/*
 * Records, for the custom elements' observer, the form-associated custom
 * elements whose form owner or disabledness a change of the children of
 * parent may have changed: those of the added or removed nodes, those of
 * parent when a disabled fieldset gained or lost a legend, and those that
 * name their form when an element with an id moved.  A move is recorded by
 * bind_mutation_moved instead.
 */
int
bind_mutation_forms_children(
	struct bind_window *window,
	struct dom_node *parent,
	struct dom_node *const *nodes,
	size_t count)
{
	struct vm_cell *stack_roots[MUTATION_STACK_ROOTS];
	struct vm_cell **roots;
	struct dom_element *host;
	struct dom_node *top;
	struct vm_heap *heap;
	size_t registered;
	size_t index;
	int watched;
	int legend;
	int named;
	int fieldset;
	int status;

	/* Only a window with a form-associated definition hears of them. */
	watched = mutation_forms_watched(window);
	if (!watched || parent->document->moving || count == 0)
		return 0;

	/* The parent and the nodes (removed ones are no longer in a tree) stay alive while records are allocated. */
	if (count > SIZE_MAX - 1U)
		return ENOMEM;
	roots = stack_roots;
	if (count + 1U > MUTATION_STACK_ROOTS) {
		roots = calloc(count + 1U, sizeof(*roots));
		if (roots == NULL)
			return ENOMEM;
	}
	heap = parent->document->heap;
	status = 0;
	for (registered = 0; registered < count + 1U; registered++) {
		if (registered == 0U) {
			roots[registered] = &parent->cell;
		} else {
			roots[registered] = &nodes[registered - 1U]->cell;
		}
		status = vm_heap_add_root(heap, &roots[registered]);
		if (status != 0)
			break;
	}

	/* Every element of the nodes, and what the nodes tell of the others. */
	legend = 0;
	named = 0;
	for (index = 0; index < count && status == 0; index++) {
		if (nodes[index]->type != DOM_ELEMENT)
			continue;
		status = mutation_forms_tree(window, nodes[index], MUTATION_FORMS_ALL);
		if (dom_element_is(nodes[index], DOM_NS_HTML, DOM_TAG_LEGEND))
			legend = 1;
		if (window->custom_form_ids && !named)
			named = mutation_tree_has_id(nodes[index]);
	}

	/* A disabled fieldset whose first legend may have changed disables other elements now. */
	fieldset = dom_element_is(parent, DOM_NS_HTML, DOM_TAG_FIELDSET);
	if (status == 0 && legend && fieldset) {
		host = (struct dom_element *)parent;
		if (dom_attribute_ascii(host, "disabled") != NULL)
			status = mutation_forms_tree(window, parent, MUTATION_FORMS_ALL);
	}

	/* An element with an id may be the form an attribute names. */
	if (status == 0 && named) {
		top = dom_tree_root(parent);
		status = mutation_forms_tree(window, top, MUTATION_FORMS_NAMED);
	}

	/* The temporary roots end after the last record owns what it reports. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(heap, &roots[registered]);
	}
	if (roots != stack_roots)
		free(roots);
	if (status != 0)
		return status;

	/* Succeeded: the elements the change concerns have their records. */
	return 0;
}

/*
 * Records the form-associated custom elements an attribute change concerns:
 * the element itself for its own disabled or form attribute, those under a
 * fieldset for its disabled attribute, and those that name their form for an
 * id.
 */
int
bind_mutation_forms_attribute(
	struct bind_window *window,
	struct dom_element *element,
	struct vm_string *name,
	int ns)
{
	struct dom_node *top;
	struct vm_cell *held;
	int watched;
	int flagged;
	int disabled;
	int form;
	int fieldset;
	int id;
	int status;

	/* Only a window with a form-associated definition hears of them, and only of attributes in no namespace. */
	watched = mutation_forms_watched(window);
	if (!watched || ns != DOM_NS_NONE)
		return 0;
	flagged = mutation_forms_element(&element->node);
	disabled = vm_string_equal_ascii(name, "disabled");
	form = vm_string_equal_ascii(name, "form");
	id = vm_string_equal_ascii(name, "id");
	fieldset = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_FIELDSET);

	/* The element's own answers. */
	if (flagged && form)
		window->custom_form_ids = 1;
	if (flagged && (disabled || form)) {
		held = &element->node.cell;
		status = vm_heap_add_root(element->node.document->heap, &held);
		if (status != 0)
			return status;
		status = mutation_forms_record(window, element, MUTATION_RECORD_FORMS);
		vm_heap_remove_root(element->node.document->heap, &held);
		if (status != 0)
			return status;
	}

	/* The elements a fieldset disables. */
	if (fieldset && disabled) {
		status = mutation_forms_tree(window, &element->node, MUTATION_FORMS_ALL);
		if (status != 0)
			return status;
	}

	/* An id may be the form an attribute names. */
	if (id && window->custom_form_ids) {
		top = dom_tree_root(&element->node);
		status = mutation_forms_tree(window, top, MUTATION_FORMS_NAMED);
		if (status != 0)
			return status;
	}

	/* Succeeded: the elements the attribute concerns have their records. */
	return 0;
}

/*
 * Records the form-associated custom elements a form owns after its reset, in
 * tree order, so that each is told to reset itself.
 */
int
bind_mutation_forms_reset(
	struct bind_window *window,
	struct dom_element *form)
{
	struct dom_element *element;
	struct dom_element *owner;
	struct dom_node *root;
	struct dom_node *walk;
	struct vm_cell *held[2];
	struct vm_heap *heap;
	size_t registered;
	int watched;
	int concerned;
	int status;

	/* Only a window with a form-associated definition hears of them. */
	watched = mutation_forms_watched(window);
	if (!watched)
		return 0;

	/* The tree and the form stay alive while records are allocated. */
	root = dom_tree_root(&form->node);
	heap = form->node.document->heap;
	held[0] = &root->cell;
	held[1] = &form->node.cell;
	status = 0;
	for (registered = 0; registered < 2U; registered++) {
		status = vm_heap_add_root(heap, &held[registered]);
		if (status != 0)
			break;
	}

	/* Each element of the tree the form owns, in tree order. */
	for (walk = root; walk != NULL && status == 0; walk = mutation_tree_following(walk, root)) {
		concerned = mutation_forms_element(walk);
		if (!concerned)
			continue;
		element = (struct dom_element *)walk;
		owner = dom_form_owner(element);
		if (owner == form)
			status = mutation_forms_record(window, element, MUTATION_RECORD_RESET);
	}

	/* The temporary roots end after the last record owns what it reports. */
	while (registered != 0U) {
		registered--;
		vm_heap_remove_root(heap, &held[registered]);
	}
	if (status != 0)
		return status;

	/* Succeeded: the form's elements have their records. */
	return 0;
}

/*
 * Meets the observers that watch the character data of a node: those registered
 * on it and on the ancestors that watch their subtree.
 *
 * The caller releases the matches.
 */
static int
mutation_character_matches(
	struct dom_node *node,
	struct mutation_matches *matches)
{
	struct mutation_registration *registrations;
	struct mutation_observer *observer;
	struct mutation_list *list;
	struct dom_node *ancestor;
	size_t index;
	int status;

	/* No registration is met until the walk finds one. */
	matches->items = matches->small;
	matches->count = 0;
	matches->capacity = MUTATION_STACK_MATCHES;
	status = 0;
	for (ancestor = node;
	     ancestor != NULL && status == 0;
	     ancestor = ancestor->parent) {
		list = (struct mutation_list *)ancestor->observers;
		if (list == NULL)
			continue;
		registrations = list->entries.items;
		for (index = 0; index < list->entries.count && status == 0; index++) {
			/* Only registrations of character data changes see this change. */
			if ((registrations[index].options & MUTATION_CHARACTER_DATA) == 0U)
				continue;

			/* An ancestor's registration needs the subtree option. */
			if (ancestor != node &&
			    (registrations[index].options & MUTATION_SUBTREE) == 0U)
				continue;

			/* The observer of a live registration is alive; the same observer is met once. */
			observer = registrations[index].core->observer;
			if (observer == NULL)
				continue;
			status = mutation_matches_add(matches, observer, (registrations[index].options & MUTATION_CHARACTER_OLD) != 0U);
		}
	}

	/* A failure keeps its precise status. */
	return status;
}

/*
 * Tells what the observers of a node's character data need to know before it changes.
 *
 * Returns 0 when nobody watches it, 1 when somebody does and none of them asks for
 * the old data, and 2 when at least one of them does.  Nothing is allocated for the
 * common case of a node nobody watches.
 */
int
bind_mutation_character_interest(
	struct dom_node *node)
{
	struct mutation_matches matches;
	size_t index;
	int interest;
	int status;

	/* The common case watches nothing: no ancestor has a list. */
	status = mutation_observed(node);
	if (!status)
		return 0;

	/* Meet the observers; an allocation failure reports the stronger answer, so the old data is kept. */
	status = mutation_character_matches(node, &matches);
	interest = 0;
	if (status != 0)
		interest = 2;
	if (matches.count != 0 && interest == 0)
		interest = 1;
	for (index = 0; index < matches.count; index++) {
		if (matches.items[index].old_value)
			interest = 2;
	}
	mutation_matches_release(&matches);

	/* Succeeded: the interest is reported. */
	return interest;
}

/*
 * Queues the records of one character data change for the observers that watch the node.
 *
 * The old data is lent by the caller, which has not allocated since it made it.
 */
int
bind_mutation_character_data(
	struct dom_document *document,
	struct dom_node *node,
	struct vm_string *old_value)
{
	struct mutation_matches matches;
	struct mutation_observer *observer;
	struct mutation_record *record;
	struct bind_window *owner;
	struct vm_heap *heap;
	struct vm_cell *roots[2];
	size_t index;
	unsigned registered;
	unsigned slot;
	int status;

	/* The common case watches nothing: no ancestor has a list, and nothing is allocated. */
	status = mutation_observed(node);
	if (!status)
		return 0;

	/* Meet the registrations of the node and of the ancestors that watch their subtree. */
	status = mutation_character_matches(node, &matches);

	/* Nobody asked for this change: nothing to build. */
	if (status != 0 || matches.count == 0) {
		mutation_matches_release(&matches);
		return status;
	}

	/* The node and the lent data stay alive while the records are allocated. */
	heap = document->heap;
	roots[0] = &node->cell;
	roots[1] = NULL;
	if (old_value != NULL)
		roots[1] = &old_value->cell;
	registered = 0;
	status = 0;
	for (slot = 0; slot < 2U; slot++) {
		status = vm_heap_add_root(heap, &roots[slot]);
		if (status != 0)
			break;
		registered++;
	}

	/* One record per observer, each with its own wish for the old data. */
	for (index = 0; index < matches.count && status == 0; index++) {
		observer = matches.items[index].observer;
		owner = mutation_owner_window(observer);
		if (owner == NULL)
			continue;
		status = mutation_record_create(owner->realm->heap, MUTATION_RECORD_CHARACTER_DATA, node, &record);
		if (status != 0)
			break;
		record->old_value = old_value;
		record->old_wanted = matches.items[index].old_value;
		status = mutation_record_publish(observer, owner, record);
	}

	/* The temporary roots end after the last record owns what it reports. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(heap, &roots[registered]);
	}
	mutation_matches_release(&matches);

	/* A failure keeps its precise status; the change itself is already committed. */
	if (status != 0)
		return status;

	/* Succeeded: every interested observer holds a record of the change. */
	return 0;
}

/* Reports whether a node holds a registration of the observer of its own (one observe call made on it). */
static int
mutation_custom_watches(
	struct dom_node *node,
	struct mutation_observer *observer)
{
	struct mutation_registration *registrations;
	struct mutation_list *list;
	size_t index;

	list = (struct mutation_list *)node->observers;
	if (list == NULL)
		return 0;
	registrations = list->entries.items;
	for (index = 0; index < list->entries.count; index++) {
		if (!registrations[index].transient && registrations[index].core->observer == observer)
			return 1;
	}
	return 0;
}

/* Whether a window's form-associated custom elements are to hear of their forms. */
static int
mutation_forms_watched(
	const struct bind_window *window)
{
	/* A detached window, or one with no such definition, hears of nothing. */
	if (window == NULL || window->detached || window->custom_observer == NULL || !window->custom_forms)
		return 0;

	/* Succeeded: the window hears of them. */
	return 1;
}

/* Whether a node is a built form-associated custom element. */
static int
mutation_forms_element(
	const struct dom_node *node)
{
	/* Only an element its definition built is told of its form. */
	if (node->type != DOM_ELEMENT || (node->flags & DOM_NODE_FORM_CUSTOM) == 0U)
		return 0;
	if (((const struct dom_element *)node)->custom_state != DOM_CUSTOM_BUILT)
		return 0;

	/* Succeeded: it is one. */
	return 1;
}

/*
 * Queues one record of a form-associated custom element for the custom elements' observer: its form owner and
 * disabledness as they are now (MUTATION_RECORD_FORMS), or its form's reset.  The caller keeps the element alive.
 */
static int
mutation_forms_record(
	struct bind_window *window,
	struct dom_element *element,
	int kind)
{
	struct mutation_observer *observer;
	struct mutation_record *record;
	struct bind_window *owner;
	struct dom_element *form;
	int disabled;
	int status;

	observer = (struct mutation_observer *)window->custom_observer;
	owner = mutation_owner_window(observer);
	if (owner == NULL)
		return 0;
	status = mutation_record_create(owner->realm->heap, kind, &element->node, &record);
	if (status != 0)
		return status;

	/* The answers are kept in the record: a later change in the same call must not replace them. */
	if (kind == MUTATION_RECORD_FORMS) {
		form = dom_form_owner(element);
		if (form != NULL)
			record->previous = &form->node;
		disabled = dom_element_disabled(element);
		if (disabled)
			record->next = &element->node;
	}
	status = mutation_record_publish(observer, owner, record);
	if (status != 0)
		return status;

	/* Succeeded: the record waits for delivery. */
	return 0;
}

/* Records the form-associated custom elements under root (and root) that the mode names, in tree order. */
static int
mutation_forms_tree(
	struct bind_window *window,
	struct dom_node *root,
	int mode)
{
	struct dom_element *element;
	struct dom_node *walk;
	struct vm_cell *held;
	struct vm_heap *heap;
	int concerned;
	int status;

	/* The tree stays alive while records are allocated. */
	heap = root->document->heap;
	held = &root->cell;
	status = vm_heap_add_root(heap, &held);
	if (status != 0)
		return status;

	/* One record for each element the mode takes. */
	walk = root;
	while (walk != NULL && status == 0) {
		concerned = mutation_forms_element(walk);
		element = (struct dom_element *)walk;
		if (concerned && (mode == MUTATION_FORMS_ALL || dom_attribute_ascii(element, "form") != NULL))
			status = mutation_forms_record(window, element, MUTATION_RECORD_FORMS);
		if (mode == MUTATION_FORMS_ALL) {
			walk = dom_shadow_following(walk, root);
		} else {
			walk = mutation_tree_following(walk, root);
		}
	}
	vm_heap_remove_root(heap, &held);
	if (status != 0)
		return status;

	/* Succeeded: the tree's elements have their records. */
	return 0;
}

/* The node after one in tree order within the tree of root, shadow trees not entered, or NULL at its end. */
static struct dom_node *
mutation_tree_following(
	const struct dom_node *node,
	const struct dom_node *root)
{
	/* A first child, else a next sibling of the node or of an ancestor below root. */
	if (node->first_child != NULL)
		return node->first_child;
	while (node != root && node->next == NULL)
		node = node->parent;
	if (node == root)
		return NULL;

	/* Succeeded: the next node. */
	return node->next;
}

/* Whether an element of the tree of root, shadow trees not entered, has a non-empty id. */
static int
mutation_tree_has_id(
	const struct dom_node *root)
{
	const struct dom_node *walk;
	const struct vm_string *id;

	for (walk = root; walk != NULL; walk = mutation_tree_following(walk, root)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		id = dom_attribute_ascii((const struct dom_element *)walk, "id");
		if (id != NULL && id->length != 0U)
			return 1;
	}

	/* Succeeded: no element of the tree has one. */
	return 0;
}

/*
 * Reports whether a node or one of its shadow-including descendants is an element a custom element definition may
 * concern (bind_custom_concerns, as the prelude's walk reads it) or a shadow root the observer does not watch yet.
 */
static int
mutation_custom_tree(
	struct dom_node *root,
	struct mutation_observer *observer)
{
	struct dom_element *element;
	struct dom_node *node;

	node = root;
	while (node != NULL) {
		if (node->type == DOM_ELEMENT) {
			element = (struct dom_element *)node;
			if (bind_custom_concerns(element, NULL))
				return 1;
			if (element->shadow_root != NULL &&
			    (!mutation_custom_watches(element->shadow_root, observer) || mutation_custom_tree(element->shadow_root, observer)))
				return 1;
		}

		/* The next node in tree order: a first child, else a next sibling of the node or of an ancestor below root. */
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}
		while (node != root && node->next == NULL)
			node = node->parent;
		if (node == root)
			break;
		node = node->next;
	}
	return 0;
}

/*
 * Reports whether root's tree, its shadow trees included, has an element or a
 * shadow root that holds a custom element registry of its own.
 */
static int
mutation_registry_tree(
	struct dom_node *root)
{
	struct dom_element *element;
	struct dom_node *node;
	int found;

	node = root;
	while (node != NULL) {
		if ((node->flags & DOM_NODE_REGISTRY_OWN) != 0U)
			return 1;

		/* The shadow tree of an element is looked at too. */
		if (node->type == DOM_ELEMENT) {
			element = (struct dom_element *)node;
			if (element->shadow_root != NULL) {
				found = mutation_registry_tree(element->shadow_root);
				if (found)
					return 1;
			}
		}

		/* The next node in tree order: a first child, else a next sibling of the node or of an ancestor below root. */
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}
		while (node != root && node->next == NULL)
			node = node->parent;
		if (node == root)
			break;
		node = node->next;
	}

	/* Succeeded: none holds one. */
	return 0;
}

/*
 * Reports whether the observer is the custom elements' observer of its window and the child-list change does not
 * concern it.  Its callback only builds, connects and disconnects the elements a definition may concern among the
 * added and removed elements and their shadow-including descendants, and watches the shadow roots it meets there:
 * a change with neither gets no record from it, and its removed nodes no transient registration of it (a later
 * change under them that concerns it reaches it when they come back).
 */
static int
mutation_custom_skips(
	struct mutation_observer *observer,
	struct mutation_custom_check *check)
{
	size_t index;

	if (observer == NULL || !observer->custom)
		return 0;

	/* A move is one record of its own to that observer, not a removal and an insertion. */
	if (check->moving || check->fresh)
		return 1;

	/* The answer is found once for each observer asked (the shadow roots it watches are its own). */
	if (check->observer != observer) {
		check->observer = observer;
		check->concerns = 0;
		for (index = 0; index < check->added_count && !check->concerns; index++)
			check->concerns = check->added[index]->type == DOM_ELEMENT && mutation_custom_tree(check->added[index], observer);
		for (index = 0; index < check->removed_count && !check->concerns; index++)
			check->concerns = check->removed[index]->type == DOM_ELEMENT && mutation_custom_tree(check->removed[index], observer);
	}
	return !check->concerns;
}

/*
 * Queues the records of one node the page's parser has put into or taken out of a parent (struct dom_document
 * children_parsed).  No script runs: the records are delivered at the next microtask checkpoint.
 */
int
bind_mutation_parsed(
	struct dom_document *document,
	struct dom_node *parent,
	struct dom_node *node,
	int removed,
	struct dom_node *previous,
	struct dom_node *next)
{
	struct bind_window *window;
	struct dom_element *element;
	int observed;
	int shadowed;
	int status;

	/* Only the page's window is told. */
	window = document->view;
	if (window == NULL || window->detached)
		return 0;

	/* Most pages watch nothing, and nothing is made for them. */
	observed = mutation_observed(parent);
	if (!observed)
		return 0;

	/*
	 * A node the parser has just made has no children, no shadow tree and no registration left by an earlier place;
	 * one that was moved has the registration the removal left on it.
	 */
	shadowed = 0;
	if (node->type == DOM_ELEMENT) {
		element = (struct dom_element *)node;
		shadowed = element->shadow_root != NULL;
	}
	window->parsed_fresh = !removed && node->first_child == NULL && node->observers == NULL && !shadowed;

	/* The record of one node, of the list it left or joined. */
	if (removed) {
		status = bind_environment_children_mutation(window, parent, NULL, 0U, &node, 1U, previous, next);
	} else {
		status = bind_environment_children_mutation(window, parent, &node, 1U, NULL, 0U, previous, next);
	}
	window->parsed_fresh = 0;
	if (status != 0)
		return status;

	/* Succeeded: every interested observer holds a record of the change. */
	return 0;
}

/*
 * Queues the records of one child-list change for the observers that watch the parent.
 *
 * The arrays are borrowed for this call.  The nodes are kept alive through the whole call,
 * since the removed ones are no longer reachable from the tree.
 */
int
bind_mutation_children(
	struct bind_window *window,
	struct dom_node *parent,
	struct dom_node *const *added,
	size_t added_count,
	struct dom_node *const *removed,
	size_t removed_count,
	struct dom_node *previous,
	struct dom_node *next)
{
	struct mutation_custom_check check;
	struct mutation_matches matches;
	struct mutation_registration *registrations;
	struct mutation_registration copy;
	struct mutation_observer *observer;
	struct mutation_record *record;
	struct mutation_list *list;
	struct bind_window *owner;
	struct dom_node *ancestor;
	struct vm_cell *stack_roots[MUTATION_STACK_ROOTS];
	struct vm_cell **roots;
	struct vm_heap *heap;
	size_t total;
	size_t index;
	size_t position;
	size_t node_index;
	size_t registered;
	int transient;
	int status;

	/* The common case watches nothing: no ancestor has a list, and nothing is allocated. */
	status = mutation_observed(parent);
	if (!status)
		return 0;

	/* Meet the registrations of the parent and of the ancestors that watch their subtree. */
	matches.items = matches.small;
	matches.count = 0;
	matches.capacity = MUTATION_STACK_MATCHES;
	check.added = added;
	check.added_count = added_count;
	check.removed = removed;
	check.removed_count = removed_count;
	check.observer = NULL;
	check.concerns = 0;
	check.moving = parent->document->moving;
	check.fresh = window != NULL && window->parsed_fresh;
	transient = 0;
	status = 0;
	for (ancestor = parent;
	     ancestor != NULL && status == 0;
	     ancestor = ancestor->parent) {
		list = (struct mutation_list *)ancestor->observers;
		if (list == NULL)
			continue;
		registrations = list->entries.items;
		for (index = 0; index < list->entries.count && status == 0; index++) {
			/* The custom elements' observer passes over a change of nodes no definition concerns. */
			observer = registrations[index].core->observer;
			if (mutation_custom_skips(observer, &check))
				continue;

			/* A subtree registration leaves a transient one on each removed node. */
			if ((registrations[index].options & MUTATION_SUBTREE) != 0U)
				transient = 1;

			/* Only registrations of child-list changes see this change. */
			if ((registrations[index].options & MUTATION_CHILD_LIST) == 0U)
				continue;

			/* An ancestor's registration needs the subtree option. */
			if (ancestor != parent &&
			    (registrations[index].options & MUTATION_SUBTREE) == 0U)
				continue;

			/* The observer of a live registration is alive; the same observer is met once. */
			if (observer == NULL)
				continue;
			status = mutation_matches_add(&matches, observer, 0);
		}
	}

	/* Without a record to make and without a removed node to leave a registration on, there is nothing to do. */
	if (status != 0 || (matches.count == 0 && (removed_count == 0 || !transient))) {
		mutation_matches_release(&matches);
		return status;
	}

	/* Reject slot-count overflow before sizing the participants' roots. */
	if (added_count > SIZE_MAX - 3U ||
	    removed_count > SIZE_MAX - 3U - added_count) {
		mutation_matches_release(&matches);
		return ENOMEM;
	}

	/* The parent, both siblings and every node of both lists stay alive through the whole call. */
	total = added_count + removed_count + 3U;
	roots = stack_roots;
	if (total > MUTATION_STACK_ROOTS) {
		roots = calloc(total, sizeof(*roots));
		if (roots == NULL) {
			mutation_matches_release(&matches);
			return ENOMEM;
		}
	}
	memset(roots, 0, total * sizeof(*roots));
	heap = parent->document->heap;
	roots[0] = &parent->cell;
	if (previous != NULL)
		roots[1] = &previous->cell;
	if (next != NULL)
		roots[2] = &next->cell;
	for (index = 0; index < added_count; index++)
		roots[index + 3U] = &added[index]->cell;
	for (index = 0; index < removed_count; index++)
		roots[index + 3U + added_count] = &removed[index]->cell;
	registered = 0;
	status = 0;
	for (index = 0; index < total; index++) {
		status = vm_heap_add_root(heap, &roots[index]);
		if (status != 0)
			break;
		registered++;
	}

	/* A removed node keeps a transient registration of every subtree registration above it. */
	for (node_index = 0; node_index < removed_count && status == 0; node_index++) {
		for (ancestor = parent;
		     ancestor != NULL && status == 0;
		     ancestor = ancestor->parent) {
			list = (struct mutation_list *)ancestor->observers;
			if (list == NULL)
				continue;
			for (position = 0; position < list->entries.count && status == 0; position++) {
				registrations = list->entries.items;
				if ((registrations[position].options & MUTATION_SUBTREE) == 0U ||
				    mutation_custom_skips(registrations[position].core->observer, &check))
					continue;

				/* The list of the removed node is allocated next, so the registration is copied first. */
				copy = registrations[position];
				status = mutation_transient_add(removed[node_index], &copy);
			}
		}
	}

	/* One record per observer, each with its own copy of the node lists. */
	for (index = 0; index < matches.count && status == 0; index++) {
		observer = matches.items[index].observer;
		owner = mutation_owner_window(observer);
		if (owner == NULL)
			continue;
		status = mutation_record_create(owner->realm->heap, MUTATION_RECORD_CHILD_LIST, parent, &record);
		if (status != 0)
			break;
		record->previous = previous;
		record->next = next;
		status = mutation_nodes_set(&record->added, added, added_count);
		if (status == 0)
			status = mutation_nodes_set(&record->removed, removed, removed_count);
		if (status == 0)
			status = mutation_record_publish(observer, owner, record);
	}

	/* The temporary roots end after the last record owns what it reports. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(heap, &roots[registered]);
	}
	if (roots != stack_roots)
		free(roots);
	mutation_matches_release(&matches);

	/* A failure keeps its precise status; the change itself is already committed. */
	if (status != 0)
		return status;

	/* Succeeded: every interested observer holds a record of the change. */
	return 0;
}

/*
 * Notifies the mutation observers of an agent (the DOM standard's notify mutation observers).
 *
 * It is the mutation observer microtask, one for every window of the agent: the observers are served in the
 * order they were made, whichever window made them, each one at its turn (its transient registrations settled,
 * its records taken, its callback called).  A callback that changes the page queues the next notification as a
 * microtask of its own.
 */
static int
mutation_notify(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_cover cover;
	struct vm_incumbent_saved saved;
	struct vm_realm *incumbent;
	struct bind_mutation_agent *agent;
	struct bind_window *window;
	struct bind_window *owner;
	struct bind_window *callback;
	struct mutation_observer *observer;
	struct vm_cell **items;
	struct vm_cell *array_root;
	struct wb_vector slots;
	vm_value array;
	vm_value arguments[2];
	vm_value callee;
	vm_value kept_callback;
	vm_value kept_incumbent;
	vm_value ignored;
	size_t index;
	size_t total;
	int status;

	(void)this_value;
	(void)args;
	(void)count;
	*result = VM_VALUE_UNDEFINED;
	cover = vm_cover_native(realm, mutation_notify);

	/* The agent of the window that queued the notification; a window that is gone has none. */
	window = bind_window_of(realm);
	if (window == NULL || window->mutation_agent == NULL)
		return 0;
	agent = window->mutation_agent;
	agent->queued = 0;
	agent->queued_in = NULL;

	/* The slots signalled so far get their events in this notification; ones signalled from now on wait for the next. */
	if (agent->slot_firing.count == 0) {
		slots = agent->slot_firing;
		agent->slot_firing = agent->slot_signals;
		agent->slot_signals = slots;
	}

	/* The observers with work leave the list now, so a callback's changes wait for the next notification. */
	total = agent->pending.count;
	agent->notifying.count = 0;
	for (index = 0; index < total; index++) {
		items = agent->pending.items;
		status = wb_vector_push(&agent->notifying, &items[index]);
		if (status != 0) {
			/* Nothing was taken: the list is served by the next notification. */
			agent->notifying.count = 0;
			return status;
		}
	}
	items = agent->pending.items;
	for (index = 0; index < total; index++)
		((struct mutation_observer *)items[index])->pending = 0;
	agent->pending.count = 0;
	status = 0;
	items = agent->notifying.items;

	/* The oldest first (an empty list has no array to sort). */
	if (total > 1U)
		qsort(items, total, sizeof(*items), mutation_compare_priority);

	/* Keeps in slots what is read after a call that may collect. */
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 2U);
	vm_pin_local(realm->heap, &array);
	vm_pin_local(realm->heap, &callee);
	vm_pin_local(realm->heap, &ignored);
	vm_pin_local(realm->heap, &kept_callback);
	vm_pin_local(realm->heap, &kept_incumbent);

	/* Each observer is served at its turn; a callback may retire a window, whose observers then have nothing left. */
	for (index = 0; index < agent->notifying.count; index++) {
		items = agent->notifying.items;
		observer = (struct mutation_observer *)items[index];

		/* The registrations left on removed nodes last until their observer is served. */
		if (observer->core->transient_count != 0U) {
			status = mutation_purge_core(observer->core, MUTATION_PURGE_TRANSIENT, 0);
			if (status != 0)
				break;
		}

		/* An observer of a gone window discards its records; a detached window keeps them for takeRecords without invoking callbacks. */
		owner = mutation_owner_window(observer);
		if (owner == NULL) {
			wb_vector_clear(&observer->records);
			continue;
		}
		if (owner->detached)
			continue;
		if (observer->records.count == 0)
			continue;

		/* The records leave the observer as one array, made in the callback's realm. */
		callback = mutation_callback_window(observer, owner);
		status = js_builtin_array(callback->realm, observer->records.items, (uint32_t)observer->records.count, &array);
		if (status != 0)
			break;
		wb_vector_clear(&observer->records);
		array_root = vm_value_as_cell(array);
		status = vm_heap_add_root(realm->heap, &array_root);
		if (status != 0)
			break;

		/*
		 * The callback is called with the records and the observer, and the
		 * observer as this; the script that made the observer is the incumbent.
		 */
		arguments[0] = array;
		arguments[1] = vm_value_cell(observer->wrapper);
		callee = observer->callback;
		kept_callback = VM_VALUE_EMPTY;
		if (callback->realm->managed)
			vm_keep(&kept_callback, callback->realm);
		incumbent = observer->incumbent;
		kept_incumbent = VM_VALUE_EMPTY;
		if (incumbent != NULL && incumbent->managed)
			vm_keep(&kept_incumbent, incumbent);
		if (incumbent != NULL)
			vm_incumbent_enter(realm->heap, incumbent, &saved);
		status = vm_function_call_covered(cover, callback->realm, &callee, &arguments[1], arguments, 2, &ignored);
		if (incumbent != NULL)
			vm_incumbent_leave(realm->heap, &saved);
		vm_heap_remove_root(realm->heap, &array_root);

		/* A callback's exception, or an error the engine could not report, is said (in the callback's window) and the next observer is served. */
		status = bind_callback_status(callback, status, "a MutationObserver");
		if (status != 0)
			break;
	}

	/* A failure leaves the observers not yet served on the list for the next notification. */
	if (status != 0) {
		index++;
		while (index < agent->notifying.count) {
			items = agent->notifying.items;
			observer = (struct mutation_observer *)items[index];
			if (!observer->pending && wb_vector_push(&agent->pending, &items[index]) == 0)
				observer->pending = 1;
			index++;
		}
	}
	wb_vector_clear(&agent->notifying);

	/* Then each signalled slot gets a slotchange that bubbles, in the order the slots were signalled. */
	if (status == 0)
		status = mutation_fire_slots(agent);

	/* Report why serving stopped early. */
	if (status != 0)
		return status;

	/* Succeeded: every observer with work was served. */
	return 0;
}

/*
 * Fires slotchange at the slots the running notification took (DOM's notify mutation observers, its last step),
 * each in the window of its document; a slot of a window that is gone or retired gets none.  A failure leaves the
 * slots not yet fired for the next notification.
 */
static int
mutation_fire_slots(
	struct bind_mutation_agent *agent)
{
	struct bind_window *window;
	struct vm_cell **items;
	struct dom_element *slot;
	size_t index;
	int canceled;
	int status;

	status = 0;
	for (index = 0; index < agent->slot_firing.count; index++) {
		items = agent->slot_firing.items;
		slot = (struct dom_element *)items[index];
		window = bind_document_window(slot->node.document);
		if (window == NULL || window->detached)
			continue;
		status = bind_fire_event(window, &slot->node, "slotchange", BIND_EVENT_BUBBLES, &canceled);
		if (status != 0)
			break;
	}

	/* The slots not fired wait for the next notification. */
	if (status != 0) {
		index++;
		while (index < agent->slot_firing.count) {
			items = agent->slot_firing.items;
			(void)wb_vector_push(&agent->slot_signals, &items[index]);
			index++;
		}
	}
	wb_vector_clear(&agent->slot_firing);
	return status;
}

/*
 * Makes the window's notification function, so that a slot can be signalled in the middle of a change of the
 * tree (when no VM cell may be made).
 */
int
bind_mutation_prepare(
	struct bind_window *window)
{
	struct vm_function *notify;
	int status;

	if (window->mutation_notify != NULL)
		return 0;
	status = js_builtin_function(window->realm, "notify", 0, mutation_notify, NULL, &notify);
	if (status != 0)
		return status;
	window->mutation_notify = (struct vm_cell *)notify;
	return 0;
}

/*
 * Signals a slot whose assigned nodes changed (the DOM standard's signal a slot change): the slot gets a
 * slotchange at the agent's next notification, which is queued.  A slot already signalled is not added again.
 * It makes no VM cell; when memory runs out the event is lost.
 */
void
bind_mutation_slot_changed(
	struct dom_document *document,
	struct dom_element *slot)
{
	struct bind_mutation_agent *agent;
	struct bind_window *window;
	struct vm_cell **items;
	struct vm_cell *cell;
	size_t index;

	window = bind_document_window(document);
	if (window == NULL || window->detached || window->mutation_notify == NULL)
		return;
	agent = mutation_agent_of(window);
	if (agent == NULL)
		return;
	items = agent->slot_signals.items;
	for (index = 0; index < agent->slot_signals.count; index++) {
		if (items[index] == &slot->node.cell)
			return;
	}
	cell = &slot->node.cell;
	if (wb_vector_push(&agent->slot_signals, &cell) != 0)
		return;
	(void)mutation_notify_queue(window);
}

/*
 * Queues the agent's notification microtask, unless it is queued already: in the realm of the agent's home window
 * while that is live, else in the window's.
 */
static int
mutation_notify_queue(
	struct bind_window *window)
{
	struct bind_mutation_agent *agent;
	struct vm_function *notify;
	int status;

	/* One notification serves all the observers of the agent (unless the queue was dropped since). */
	agent = mutation_agent_of(window);
	if (agent == NULL)
		return ENOMEM;
	if (agent->queued && agent->generation == vm_jobs_generation(window->realm->heap))
		return 0;

	/* A frame retired later does not drop a notification queued in the home window. */
	if (agent->home != NULL && !agent->home->detached)
		window = agent->home;
	if (window->detached)
		return 0;

	/* The function is made once for the window. */
	if (window->mutation_notify == NULL) {
		status = js_builtin_function(window->realm, "notify", 0, mutation_notify, NULL, &notify);
		if (status != 0)
			return status;
		window->mutation_notify = (struct vm_cell *)notify;
	}
	status = vm_enqueue_job(window->realm, vm_value_cell(window->mutation_notify), VM_VALUE_UNDEFINED);
	if (status != 0)
		return status;
	agent->queued = 1;
	agent->generation = vm_jobs_generation(window->realm->heap);
	agent->queued_in = window->realm;

	/* Succeeded: the observers are notified when the microtasks run. */
	return 0;
}

/* Queues the agent's notification in the window of an observer or slot that waits, when one is live. */
static int
mutation_agent_requeue(
	struct bind_mutation_agent *agent)
{
	struct bind_window *window;
	struct vm_cell **items;
	size_t index;

	items = agent->pending.items;
	for (index = 0; index < agent->pending.count; index++) {
		window = mutation_owner_window((struct mutation_observer *)items[index]);
		if (window != NULL && !window->detached)
			return mutation_notify_queue(window);
	}
	items = agent->slot_signals.items;
	for (index = 0; index < agent->slot_signals.count; index++) {
		window = bind_document_window(((struct dom_element *)items[index])->node.document);
		if (window != NULL && !window->detached)
			return mutation_notify_queue(window);
	}

	/* Succeeded: nothing live waits. */
	return 0;
}

/*
 * Queues the notification again when observers of the agent wait but no microtask is queued for them (the
 * queue of microtasks was dropped by an error or a retired task).
 */
int
bind_mutation_requeue(
	struct bind_window *window)
{
	struct bind_mutation_agent *agent;

	/* Nothing waits. */
	agent = window->mutation_agent;
	if (agent == NULL || window->detached || (agent->pending.count == 0 && agent->slot_signals.count == 0))
		return 0;

	/* The notification serves what waits. */
	return mutation_notify_queue(window);
}

/*
 * Notes that the microtasks of the window's realm were dropped or have all run (all: those of the whole
 * agent), so the agent's notification is no longer queued there.
 */
void
bind_mutation_dropped(
	struct bind_window *window,
	int all)
{
	struct bind_mutation_agent *agent;

	agent = window->mutation_agent;
	if (agent == NULL || (!all && agent->queued_in != window->realm))
		return;
	agent->queued = 0;
	agent->queued_in = NULL;
}

/* Marks what an observer keeps: its object, callback, window and waiting records. */
static void
mutation_observer_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct mutation_observer *observer;

	/* The object is the receiver of the callback, so it lives as long as the observer. */
	observer = (struct mutation_observer *)cell;
	VM_HEAP_VISIT_FIELD(visitor->heap, observer->wrapper);
	vm_visit_value(visitor, &observer->callback);
	if (observer->owner_global != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, observer->owner_global);
	if (observer->incumbent != NULL && observer->incumbent->managed)
		vm_visit_fixed(visitor, &observer->incumbent->cell);

	/* The waiting records are delivered later, so they must survive until then. */
	vm_visit_values(visitor, observer->records.items, observer->records.count);

	/* Succeeded: the observer's graph is reachable. */
	return;
}

#if VM_HEAP_NEW
/* Lets the observer's core know the observer native body is gone, and frees its C storage. */
static void
mutation_observer_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct mutation_observer *observer;

	UNUSED_PARAMETER(heap);

	/* No other cell is read: the core is C memory the registrations still count. */
	observer = (struct mutation_observer *)(void *)native;
	wb_vector_release(&observer->records);
	if (observer->core != NULL) {
		observer->core->observer = NULL;
		mutation_core_release(observer->core);
		observer->core = NULL;
	}

	/* Succeeded: the dead observer owns no C storage. */
	return;
}
#else
/* Lets the observer's core know the observer is gone, and frees the observer's C storage. */
static void
mutation_observer_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct mutation_observer *observer;

	UNUSED_PARAMETER(heap);

	/* No other cell is read: the core is C memory the registrations still count. */
	observer = (struct mutation_observer *)cell;
	wb_vector_release(&observer->records);
	if (observer->core != NULL) {
		observer->core->observer = NULL;
		mutation_core_release(observer->core);
		observer->core = NULL;
	}

	/* Succeeded: the dead observer owns no C storage. */
	return;
}
#endif

/* Marks the node a list belongs to, and the observers and filters its registrations name. */
static void
mutation_list_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct mutation_list *list;
	struct mutation_registration *registrations;
	size_t index;

	/* The list and its node are collected together, so each keeps the other. */
	list = (struct mutation_list *)cell;
	if (list->node != NULL)
		vm_visit_fixed(visitor, &list->node->cell);

	/* A registration keeps its observer and its filter alive for as long as it exists. */
	registrations = list->entries.items;
	for (index = 0; index < list->entries.count; index++) {
		if (registrations[index].core->observer != NULL)
			vm_visit_fixed(visitor, &registrations[index].core->observer->cell);
		if (registrations[index].filter != NULL)
			VM_HEAP_TRACE_FIELD(visitor->heap, registrations[index].filter);
	}

	/* Succeeded: the list's graph is reachable. */
	return;
}

#if VM_HEAP_NEW
/* Gives back what the registrations of a dead list native body counted, without reading its node or observers. */
static void
mutation_list_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct mutation_list *list;
	struct mutation_registration *registrations;
	size_t index;

	UNUSED_PARAMETER(heap);

	/* Each registration unnames the list from its core and gives back its reference. */
	list = (struct mutation_list *)(void *)native;
	registrations = list->entries.items;
	for (index = 0; index < list->entries.count; index++)
		mutation_registration_drop(list, &registrations[index]);
	wb_vector_release(&list->entries);

	/* Succeeded: the dead list owns no C storage. */
	return;
}
#else
/* Gives back what the registrations of a dead list counted, without reading its node or observers. */
static void
mutation_list_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct mutation_list *list;
	struct mutation_registration *registrations;
	size_t index;

	UNUSED_PARAMETER(heap);

	/* Each registration unnames the list from its core and gives back its reference. */
	list = (struct mutation_list *)cell;
	registrations = list->entries.items;
	for (index = 0; index < list->entries.count; index++)
		mutation_registration_drop(list, &registrations[index]);
	wb_vector_release(&list->entries);

	/* Succeeded: the dead list owns no C storage. */
	return;
}
#endif

/* Marks the nodes, strings and lists a record reports. */
static void
mutation_record_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct mutation_record *record;
	size_t index;

	/* The target and the two siblings. */
	record = (struct mutation_record *)cell;
	VM_HEAP_VISIT_FIELD(visitor->heap, record->target);
	VM_HEAP_VISIT_FIELD(visitor->heap, record->previous);
	VM_HEAP_VISIT_FIELD(visitor->heap, record->next);

	/* The nodes that were added and removed. */
	if (record->added.count == 1U) {
		VM_HEAP_VISIT_FIELD(visitor->heap, record->added.one);
	} else {
		for (index = 0; index < record->added.count; index++)
			VM_HEAP_VISIT_FIELD(visitor->heap, record->added.many[index]);
	}
	if (record->removed.count == 1U) {
		VM_HEAP_VISIT_FIELD(visitor->heap, record->removed.one);
	} else {
		for (index = 0; index < record->removed.count; index++)
			VM_HEAP_VISIT_FIELD(visitor->heap, record->removed.many[index]);
	}

	/* The attribute's name, namespace and old value. */
	VM_HEAP_VISIT_FIELD(visitor->heap, record->name);
	VM_HEAP_VISIT_FIELD(visitor->heap, record->namespace_uri);
	VM_HEAP_VISIT_FIELD(visitor->heap, record->old_value);

	/* The lists the script has already read stay the same objects. */
	VM_HEAP_VISIT_FIELD(visitor->heap, record->added_list);
	VM_HEAP_VISIT_FIELD(visitor->heap, record->removed_list);
	if (record->global != NULL)
		VM_HEAP_TRACE_FIELD(visitor->heap, record->global);

	/* Succeeded: the record's graph is reachable. */
	return;
}

#if VM_HEAP_NEW
/* Frees the arrays of a record native body that named many nodes. */
static void
mutation_record_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct mutation_record *record;

	UNUSED_PARAMETER(heap);

	/* The inline single node needs nothing. */
	record = (struct mutation_record *)(void *)native;
	if (record->added.count > 1U)
		free(record->added.many);
	if (record->removed.count > 1U)
		free(record->removed.many);

	/* Succeeded: the dead record owns no C storage. */
	return;
}
#else
/* Frees the arrays of a record that named many nodes. */
static void
mutation_record_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct mutation_record *record;

	UNUSED_PARAMETER(heap);

	/* The inline single node needs nothing. */
	record = (struct mutation_record *)cell;
	if (record->added.count > 1U)
		free(record->added.many);
	if (record->removed.count > 1U)
		free(record->removed.many);

	/* Succeeded: the dead record owns no C storage. */
	return;
}
#endif

/* Gives back one reference to a core, and frees it when the observer and every registration let go. */
static void
mutation_core_release(
	struct mutation_core *core)
{
	/* Every caller gives back exactly one reference it holds. */
	assert(core->references != 0U);
	core->references--;
	if (core->references != 0U)
		return;

	/* Nothing counts the core any more. */
	wb_vector_release(&core->lists);
	free(core);

	/* Succeeded: the core is gone. */
	return;
}

/* Removes one mention of a list from a core's list of lists. */
static void
mutation_core_unlist(
	struct mutation_core *core,
	struct mutation_list *list)
{
	struct mutation_list **lists;
	size_t index;

	/* The last mention fills the gap; the order of the lists does not matter. */
	lists = core->lists.items;
	for (index = core->lists.count; index > 0; index--) {
		if (lists[index - 1U] != list)
			continue;
		lists[index - 1U] = lists[core->lists.count - 1U];
		wb_vector_pop(&core->lists);
		return;
	}

	/* Succeeded: the list is not named once more than it has registrations. */
	return;
}

/* Gives back what one registration of a list counted in its core, without touching the list's node. */
static void
mutation_registration_drop(
	struct mutation_list *list,
	struct mutation_registration *registration)
{
	struct mutation_core *core;

	/* The core stops naming the list for this registration, then loses the registration's reference. */
	core = registration->core;
	if (registration->transient)
		core->transient_count--;
	mutation_core_unlist(core, list);
	mutation_core_release(core);

	/* Succeeded: the registration counts for nothing. */
	return;
}

/* Removes one registration from a list, and takes an emptied list off its node. */
static void
mutation_list_remove(
	struct mutation_list *list,
	size_t index)
{
	struct mutation_registration *registrations;
	struct mutation_registration gone;

	/* The registration leaves the list before its core is given back. */
	registrations = list->entries.items;
	gone = registrations[index];
	if (index + 1U < list->entries.count)
		memmove(&registrations[index], &registrations[index + 1U], (list->entries.count - index - 1U) * sizeof(*registrations));
	list->entries.count--;
	mutation_registration_drop(list, &gone);

	/* A node nobody watches has no list, so the common test stays one pointer. */
	if (list->entries.count == 0 && list->node != NULL && list->node->observers == &list->cell)
		list->node->observers = NULL;

	/* Succeeded: the registration is gone. */
	return;
}

/* Removes the registrations of one core from a list that the mode names. */
static void
mutation_list_purge(
	struct mutation_list *list,
	struct mutation_core *core,
	int mode,
	uint32_t source_id)
{
	struct mutation_registration *registrations;
	size_t index;
	int wanted;

	/* The registrations are walked from the end, so removing one does not move the rest to be seen. */
	for (index = list->entries.count; index > 0; index--) {
		registrations = list->entries.items;
		if (registrations[index - 1U].core != core)
			continue;
		wanted = 0;
		if (mode == MUTATION_PURGE_ALL)
			wanted = 1;
		else if (mode == MUTATION_PURGE_TRANSIENT)
			wanted = registrations[index - 1U].transient;
		else if (registrations[index - 1U].transient && registrations[index - 1U].source_id == source_id)
			wanted = 1;
		if (wanted)
			mutation_list_remove(list, index - 1U);
	}

	/* Succeeded: no registration of the core that the mode names is left in the list. */
	return;
}

/* Reports the list of a node, making it when the node has none. */
static int
mutation_list_attach(
	struct dom_node *node,
	struct mutation_list **list)
{
	struct mutation_list *made;
	struct vm_cell *root;
	int status;

	/* A watched node keeps its list. */
	if (node->observers != NULL) {
		*list = (struct mutation_list *)node->observers;
		return 0;
	}

	/* The node stays alive while the list is allocated. */
	root = &node->cell;
	status = vm_heap_add_root(node->document->heap, &root);
	if (status != 0)
		return status;

	/* The new list names its node and is published at once, so the node's trace finds it. */
#if VM_HEAP_NEW
	made = (struct mutation_list *)(void *)vm_native_new(node->document->heap, &mutation_list_class, sizeof(*made));
#else
	made = vm_heap_alloc(node->document->heap, &mutation_list_type, sizeof(*made));
#endif
	if (made == NULL) {
		vm_heap_remove_root(node->document->heap, &root);
		return ENOMEM;
	}
	made->node = node;
	wb_vector_init(&made->entries, sizeof(struct mutation_registration));
	node->observers = &made->cell;
	node->document->mutation_watched = 1;
	dom_node_barrier(node, made);
	vm_heap_remove_root(node->document->heap, &root);

	/* Succeeded: the node has its list. */
	*list = made;
	return 0;
}

/* Adds one registration to a list, counting it in its core. */
static int
mutation_list_add(
	struct vm_heap *heap,
	struct mutation_list *list,
	struct mutation_core *core,
	unsigned options,
	struct vm_cell *filter,
	uint32_t id,
	int transient,
	uint32_t source_id)
{
	struct mutation_registration made;
	int status;

	/* The core names the list first, so a failure of the second step has one thing to undo. */
	status = wb_vector_push(&core->lists, &list);
	if (status != 0)
		return status;

	/* The registration. */
	made.core = core;
	made.filter = filter;
	made.id = id;
	made.source_id = source_id;
	made.options = options;
	made.transient = transient;
	status = wb_vector_push(&list->entries, &made);
	if (status != 0) {
		wb_vector_pop(&core->lists);
		return status;
	}
	vm_heap_barrier(heap, &list->cell, filter);
	vm_heap_barrier(heap, &list->cell, core->observer);

	/* The registration counts in the core until it is removed. */
	core->references++;
	if (transient)
		core->transient_count++;

	/* Succeeded: the list holds the registration. */
	return 0;
}

/* Removes registrations of a core from every list that holds one. */
static int
mutation_purge_core(
	struct mutation_core *core,
	int mode,
	uint32_t source_id)
{
	struct mutation_list **snapshot;
	struct mutation_list **lists;
	size_t count;
	size_t index;

	/* Removing a registration changes the core's lists, so a copy of them is walked. */
	count = core->lists.count;
	if (count == 0)
		return 0;
	snapshot = malloc(count * sizeof(*snapshot));
	if (snapshot == NULL)
		return ENOMEM;
	lists = core->lists.items;
	memcpy(snapshot, lists, count * sizeof(*snapshot));

	/* Every list is purged; one that was named more than once has nothing left the second time. */
	for (index = 0; index < count; index++)
		mutation_list_purge(snapshot[index], core, mode, source_id);
	free(snapshot);

	/* Succeeded: the registrations the mode names are gone. */
	return 0;
}

/* Reports the window an observer delivers in, or NULL when it is gone or retired. */
static struct bind_window *
mutation_owner_window(
	struct mutation_observer *observer)
{
	struct bind_window *window;
	struct vm_realm *realm;

	/* The owner global's payload is the realm of the window the observer was made in. */
	if (observer->owner_global == NULL || !vm_value_is_cell(vm_object_now(observer->owner_global)->internal))
		return NULL;
	realm = (struct vm_realm *)vm_value_as_cell(vm_object_now(observer->owner_global)->internal);

	/* A window that released its host takes no more records; a detached one still delivers while alive. */
	window = bind_window_of(realm);
	if (window == NULL)
		return NULL;

	/* Succeeded: the window that delivers this observer's records. */
	return window;
}

/*
 * Reports the window whose realm makes what an observer's callback is given (the records, their lists and their
 * array), as Chromium makes them: that of the callback function, else the observer's own window.
 */
static struct bind_window *
mutation_callback_window(
	struct mutation_observer *observer,
	struct bind_window *owner)
{
	struct vm_function *function;
	struct bind_window *window;

	/* Only an ordinary function knows its realm. */
	if (!vm_value_is_object(observer->callback) || vm_value_as_cell(observer->callback)->type != &vm_function_type)
		return owner;
	function = vm_function_of(observer->callback);
	if (function->realm == NULL)
		return owner;

	/* A window that is gone, retired or of another heap leaves it to the observer's. */
	window = bind_window_of(function->realm);
	if (window == NULL || window->detached || window->realm->heap != owner->realm->heap)
		return owner;

	/* Succeeded: the callback's window. */
	return window;
}

/* Puts an observer on its agent's list of observers to serve by the notification microtask. */
static int
mutation_pending_add(
	struct bind_window *window,
	struct mutation_observer *observer)
{
	struct vm_cell *cell;
	int status;

	/* A change queues the notification microtask once, whether or not its observer already waits. */
	status = mutation_notify_queue(window);
	if (status != 0)
		return status;

	/* An observer already waiting is served once. */
	if (observer->pending)
		return 0;

	/* The window's trace keeps the observer alive from here on. */
	cell = &observer->cell;
	status = wb_vector_push(&window->mutation_agent->pending, &cell);
	if (status != 0)
		return status;
	observer->pending = 1;

	/* Succeeded: the observer is served by the notification microtask. */
	return 0;
}

/* Remembers an observer a mutation reaches, once, and whether any registration wants the old value. */
static int
mutation_matches_add(
	struct mutation_matches *matches,
	struct mutation_observer *observer,
	int old_value)
{
	struct mutation_match *grown;
	size_t index;
	size_t capacity;

	/* A second registration of the same observer asks for the same record. */
	for (index = 0; index < matches->count; index++) {
		if (matches->items[index].observer != observer)
			continue;
		if (old_value)
			matches->items[index].old_value = 1;
		return 0;
	}

	/* More observers than the inline room move to the heap. */
	if (matches->count == matches->capacity) {
		capacity = matches->capacity * 2U;
		grown = malloc(capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		memcpy(grown, matches->items, matches->count * sizeof(*grown));
		if (matches->items != matches->small)
			free(matches->items);
		matches->items = grown;
		matches->capacity = capacity;
	}

	/* The new observer. */
	matches->items[matches->count].observer = observer;
	matches->items[matches->count].old_value = old_value;
	matches->count++;

	/* Succeeded: the observer is remembered. */
	return 0;
}

/* Frees the observers a mutation reached, when they outgrew the inline room. */
static void
mutation_matches_release(
	struct mutation_matches *matches)
{
	/* Only a grown array was allocated. */
	if (matches->items != matches->small)
		free(matches->items);
	matches->items = matches->small;
	matches->count = 0;

	/* Succeeded: nothing is held. */
	return;
}

/* Reports whether the node or one of its ancestors is watched by any observer. */
static int
mutation_observed(
	struct dom_node *node)
{
	struct dom_node *ancestor;

	/* A document whose nodes nobody ever watched has none to look for. */
	if (!node->document->mutation_watched)
		return 0;

	/* The shadow root ends the walk, since it has no parent. */
	for (ancestor = node; ancestor != NULL; ancestor = ancestor->parent) {
		if (ancestor->observers != NULL)
			return 1;
	}

	/* Succeeded: no observer watches the node. */
	return 0;
}

/* Reports whether the node or one of its ancestors is watched by any observer, for the changes that hold nodes only for a record. */
int
bind_mutation_watched(
	struct dom_node *node)
{
	int watched;

	/* The answer of the walk over the node and its ancestors. */
	watched = mutation_observed(node);

	/* Succeeded: the answer is reported. */
	return watched;
}

/* Leaves a transient registration on a removed node for the observer a subtree registration belongs to. */
static int
mutation_transient_add(
	struct dom_node *node,
	const struct mutation_registration *source)
{
	struct mutation_registration *registrations;
	struct mutation_observer *observer;
	struct mutation_list *list;
	struct bind_window *owner;
	uint32_t source_id;
	size_t index;
	int status;

	/* A registration whose observer is gone or whose window is retired leaves nothing to settle. */
	observer = source->core->observer;
	if (observer == NULL)
		return 0;
	owner = mutation_owner_window(observer);
	if (owner == NULL)
		return 0;

	/* A transient registration names the registration it ultimately came from. */
	source_id = source->id;
	if (source->transient)
		source_id = source->source_id;

	/* The same source leaves one registration on a node, however often the node is removed. */
	list = (struct mutation_list *)node->observers;
	if (list != NULL) {
		registrations = list->entries.items;
		for (index = 0; index < list->entries.count; index++) {
			if (registrations[index].core == source->core &&
			    registrations[index].transient &&
			    registrations[index].source_id == source_id)
				return 0;
		}
	}

	/* The registration. */
	status = mutation_list_attach(node, &list);
	if (status != 0)
		return status;
	status = mutation_list_add(node->document->heap, list, source->core, source->options, source->filter, 0, 1, source_id);
	if (status != 0)
		return status;

	/* The observer is served at the next checkpoint, which removes the registration again. */
	status = mutation_pending_add(owner, observer);
	if (status != 0)
		return status;

	/* Succeeded: the removed node reports changes to its old subtree's observer until then. */
	return 0;
}

/* Makes the cell of one record for an observer's heap, with nothing filled but its kind and target. */
static int
mutation_record_create(
	struct vm_heap *heap,
	int kind,
	struct dom_node *target,
	struct mutation_record **record)
{
	struct mutation_record *made;

	/* The cell comes zeroed, so every other field starts empty. */
#if VM_HEAP_NEW
	made = (struct mutation_record *)(void *)vm_native_new(heap, &mutation_record_class, sizeof(*made));
#else
	made = vm_heap_alloc(heap, &mutation_record_type, sizeof(*made));
#endif
	if (made == NULL)
		return ENOMEM;
	made->kind = kind;
	made->target = target;

	/* Succeeded: the caller fills the rest before publishing the record. */
	*record = made;
	return 0;
}

/* Copies a list of nodes into a record's side of a child-list change. */
static int
mutation_nodes_set(
	struct mutation_nodes *nodes,
	struct dom_node *const *source,
	size_t count)
{
	struct dom_node **many;

	/* An empty side stays empty, and one node needs no storage. */
	if (count == 0)
		return 0;
	if (count == 1U) {
		nodes->one = source[0];
		nodes->count = 1U;
		return 0;
	}

	/* Several nodes get an array of their own, which the record frees when it is collected. */
	many = malloc(count * sizeof(*many));
	if (many == NULL)
		return ENOMEM;
	memcpy(many, source, count * sizeof(*many));
	nodes->many = many;
	nodes->count = count;

	/* Succeeded: the record owns its copy. */
	return 0;
}

/* Reports the nodes of one side of a record as an array. */
static struct dom_node *const *
mutation_nodes_array(
	const struct mutation_nodes *nodes)
{
	/* One node is kept inline. */
	if (nodes->count == 1U)
		return &nodes->one;

	/* Succeeded: the array of several nodes (NULL for none). */
	return nodes->many;
}

/* Makes the record's object and puts it in its observer's queue. */
static int
mutation_record_publish(
	struct mutation_observer *observer,
	struct bind_window *owner,
	struct mutation_record *record)
{
	struct bind_window *made_in;
	struct vm_object *wrapper;
	struct vm_cell *root;
	vm_value value;
	int status;

	/* The record stays alive while its object is allocated. */
	root = &record->cell;
	status = vm_heap_add_root(owner->realm->heap, &root);
	if (status != 0)
		return status;

	/* The object is an instance of the MutationRecord of the callback's window, which makes its lists as well. */
	made_in = mutation_callback_window(observer, owner);
	wrapper = vm_object_create(owner->realm->heap, made_in->prototypes[BIND_MUTATION_RECORD]);
	if (wrapper == NULL) {
		vm_heap_remove_root(owner->realm->heap, &root);
		return ENOMEM;
	}
	record->global = made_in->realm->anchor;
	vm_heap_barrier(owner->realm->heap, &record->cell, made_in->realm->anchor);
	wrapper->kind = VM_KIND_PLATFORM;
	wrapper->internal = vm_value_cell(record);
	wrapper->native_operations = &mutation_record_native;

	/* The observer's queue keeps the object, and the object keeps the record. */
	value = vm_value_cell(wrapper);
	status = wb_vector_push(&observer->records, &value);
	vm_heap_barrier_value(owner->realm->heap, &observer->cell, value);
	vm_heap_remove_root(owner->realm->heap, &root);
	if (status != 0)
		return status;

	/* A custom element hears of a change at the end of the call that made it, but of the reset a click made at the next checkpoint. */
	if (observer->custom && vm_heap_in_native(owner->realm->heap) &&
	    (record->kind != MUTATION_RECORD_RESET || owner->reset_called)) {
		vm_heap_reactions_queued(owner->realm->heap);
		if (observer->pending)
			return 0;
		root = &observer->cell;
		if (mutation_agent_of(owner) == NULL)
			return ENOMEM;
		status = wb_vector_push(&owner->mutation_agent->pending, &root);
		if (status != 0)
			return status;
		observer->pending = 1;
		return 0;
	}

	/* The observer is served at the next checkpoint. */
	status = mutation_pending_add(owner, observer);
	if (status != 0)
		return status;

	/* Succeeded: the record waits for delivery. */
	return 0;
}

/* Reports the record a receiver stands for, or throws the error of a receiver that is not a record. */
static int
mutation_record_of(
	struct vm_realm *realm,
	vm_value receiver,
	struct mutation_record **record)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int status;

	/* Only an object that was published as a record, never a lookalike with the same prototype. */
	if (!vm_value_is_object(receiver)) {
		status = bind_throw_illegal(realm);
		return status;
	}
	object = vm_object_of(receiver);
	if (object->native_operations != &mutation_record_native || !vm_value_is_cell(object->internal)) {
		status = bind_throw_illegal(realm);
		return status;
	}
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &mutation_record_class.cell) {
#else
	if (cell->type != &mutation_record_type) {
#endif
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the receiver's record. */
	*record = (struct mutation_record *)cell;
	return 0;
}

/* Reports the observer a receiver stands for, or throws the error of a receiver that is not an observer. */
static int
mutation_observer_of(
	struct vm_realm *realm,
	vm_value receiver,
	struct mutation_observer **observer)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int status;

	/* Only an object that a MutationObserver constructor made. */
	if (!vm_value_is_object(receiver)) {
		status = bind_throw_illegal(realm);
		return status;
	}
	object = vm_object_of(receiver);
	if (object->native_operations != &mutation_observer_native || !vm_value_is_cell(object->internal)) {
		status = bind_throw_illegal(realm);
		return status;
	}
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &mutation_observer_class.cell) {
#else
	if (cell->type != &mutation_observer_type) {
#endif
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the receiver's observer. */
	*observer = (struct mutation_observer *)cell;
	return 0;
}

/* Reports the window that owns the objects made for a node: its document's, or the running realm's. */
static struct bind_window *
mutation_window_for(
	struct vm_realm *realm,
	struct dom_node *node)
{
	struct bind_window *window;

	/* The node's own document knows its window (a template's contents, that of the document they are for). */
	window = bind_document_window(node->document);
	if (window != NULL)
		return window;

	/* A document without a view is served by the realm that is asking. */
	window = bind_window_of(realm);

	/* Succeeded: the window to make objects in (NULL when there is none). */
	return window;
}

/* Reports the addedNodes or removedNodes list of a record, making it the first time it is read. */
static int
mutation_record_list(
	struct vm_realm *realm,
	struct mutation_record *record,
	int removed,
	vm_value *result)
{
	struct bind_window *window;
	struct mutation_nodes *nodes;
	struct vm_object **slot;
	struct vm_object *wrapper;
	vm_value made;
	size_t mark;
	int status;

	/* A list that was read once is the same object again. */
	slot = &record->added_list;
	nodes = &record->added;
	if (removed) {
		slot = &record->removed_list;
		nodes = &record->removed;
	}
	if (*slot != NULL) {
		*result = vm_value_cell(*slot);
		return 0;
	}

	/* The lists belong to the window the record was made in while it lives, else to that of the changed node. */
	window = NULL;
	if (record->global != NULL && vm_value_is_cell(vm_object_now(record->global)->internal))
		window = bind_window_of((struct vm_realm *)vm_value_as_cell(vm_object_now(record->global)->internal));
	if (window == NULL || window->detached)
		window = mutation_window_for(realm, record->target);
	if (window == NULL)
		return EINVAL;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &made);

	/* An attribute or character data change has an empty NodeList; a child-list change has a snapshot of its nodes. */
	if (record->kind != MUTATION_RECORD_CHILD_LIST) {
		status = bind_empty_node_list(window, &made);
	} else {
		status = bind_static_node_list(window->realm, record->target, mutation_nodes_array(nodes), nodes->count, &made);
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* A snapshot takes the prototype of its node's document; a record's list takes that of the record's window. */
	wrapper = vm_object_of(made);
	if (!vm_same_object_at(vm_object_prototype(wrapper), window->prototypes[BIND_NODE_LIST])) {
		vm_object_put_prototype(realm->heap, wrapper, window->prototypes[BIND_NODE_LIST]);
	}

	/* The record keeps the list from now on. */
	*slot = vm_object_of(made);
	vm_heap_barrier_value(realm->heap, &record->cell, made);
	*result = made;

	/* Succeeded: the list is reported. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reports a record's type: "attributes", "characterData" or "childList". */
static int
mutation_record_type_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct mutation_record *record;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a record has a type. */
	status = mutation_record_of(realm, this_value, &record);
	if (status != 0)
		return status;

	/* Each kind has its own name. */
	if (record->kind == MUTATION_RECORD_ATTRIBUTES) {
		status = bind_string(realm, "attributes", result);
	} else if (record->kind == MUTATION_RECORD_CHARACTER_DATA) {
		status = bind_string(realm, "characterData", result);
	} else if (record->kind == MUTATION_RECORD_ADOPTED) {
		status = bind_string(realm, "adopted", result);
	} else if (record->kind == MUTATION_RECORD_MOVED) {
		status = bind_string(realm, "moved", result);
	} else if (record->kind == MUTATION_RECORD_MADE) {
		status = bind_string(realm, "made", result);
	} else if (record->kind == MUTATION_RECORD_FORMS) {
		status = bind_string(realm, "forms", result);
	} else if (record->kind == MUTATION_RECORD_RESET) {
		status = bind_string(realm, "formreset", result);
	} else {
		status = bind_string(realm, "childList", result);
	}
	if (status != 0)
		return status;

	/* Succeeded: the type is reported. */
	return 0;
}

/* Reports the node whose attributes or children changed. */
static int
mutation_record_target_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct mutation_record *record;
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a record has a target. */
	status = mutation_record_of(realm, this_value, &record);
	if (status != 0)
		return status;

	/* The object of the node, made the first time a script asks for it. */
	window = mutation_window_for(realm, record->target);
	if (window == NULL)
		return EINVAL;
	status = bind_wrap(window, record->target, result);
	if (status != 0)
		return status;

	/* Succeeded: the target is reported. */
	return 0;
}

/* Reports the nodes a child-list change added (an empty list for an attribute change). */
static int
mutation_record_added_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct mutation_record *record;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a record has node lists. */
	status = mutation_record_of(realm, this_value, &record);
	if (status != 0)
		return status;
	status = mutation_record_list(realm, record, 0, result);
	if (status != 0)
		return status;

	/* Succeeded: the list is reported. */
	return 0;
}

/* Reports the nodes a child-list change removed (an empty list for an attribute change). */
static int
mutation_record_removed_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct mutation_record *record;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a record has node lists. */
	status = mutation_record_of(realm, this_value, &record);
	if (status != 0)
		return status;
	status = mutation_record_list(realm, record, 1, result);
	if (status != 0)
		return status;

	/* Succeeded: the list is reported. */
	return 0;
}

/* Reports the sibling before the added or removed nodes, or null. */
static int
mutation_record_previous_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct mutation_record *record;
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a record has siblings. */
	status = mutation_record_of(realm, this_value, &record);
	if (status != 0)
		return status;

	/* An attribute change names no sibling. */
	*result = VM_VALUE_NULL;
	if (record->previous == NULL)
		return 0;

	/* The object of the sibling. */
	window = mutation_window_for(realm, record->previous);
	if (window == NULL)
		return EINVAL;
	status = bind_wrap(window, record->previous, result);
	if (status != 0)
		return status;

	/* Succeeded: the sibling is reported. */
	return 0;
}

/* Reports the sibling after the added or removed nodes, or null. */
static int
mutation_record_next_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct mutation_record *record;
	struct bind_window *window;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a record has siblings. */
	status = mutation_record_of(realm, this_value, &record);
	if (status != 0)
		return status;

	/* An attribute change names no sibling. */
	*result = VM_VALUE_NULL;
	if (record->next == NULL)
		return 0;

	/* The object of the sibling. */
	window = mutation_window_for(realm, record->next);
	if (window == NULL)
		return EINVAL;
	status = bind_wrap(window, record->next, result);
	if (status != 0)
		return status;

	/* Succeeded: the sibling is reported. */
	return 0;
}

/* Reports the name of the attribute that changed, or null. */
static int
mutation_record_name_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct mutation_record *record;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a record has an attribute name. */
	status = mutation_record_of(realm, this_value, &record);
	if (status != 0)
		return status;

	/* A child-list change names no attribute. */
	*result = VM_VALUE_NULL;
	if (record->name != NULL)
		*result = vm_value_cell(record->name);

	/* Succeeded: the name is reported. */
	return 0;
}

/* Reports the namespace of the attribute that changed, or null. */
static int
mutation_record_namespace_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct mutation_record *record;
	const char *builtin;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a record has an attribute namespace. */
	status = mutation_record_of(realm, this_value, &record);
	if (status != 0)
		return status;

	/* A child-list change, and an attribute of no namespace, have none. */
	*result = VM_VALUE_NULL;
	if (record->name == NULL)
		return 0;

	/* The attribute's own namespace, or the one its class implies. */
	if (record->namespace_uri != NULL) {
		*result = vm_value_cell(record->namespace_uri);
		return 0;
	}
	builtin = dom_namespace_uri_ascii(record->ns);
	if (builtin == NULL)
		return 0;
	status = bind_string(realm, builtin, result);
	if (status != 0)
		return status;

	/* Succeeded: the namespace is reported. */
	return 0;
}

/* Reports the attribute's value before the change when the observer asked for it, or null. */
static int
mutation_record_old_value_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct mutation_record *record;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a record has an old value. */
	status = mutation_record_of(realm, this_value, &record);
	if (status != 0)
		return status;

	/* Each observer asked for the old value or not when it registered. */
	*result = VM_VALUE_NULL;
	if (record->old_wanted && record->old_value != NULL)
		*result = vm_value_cell(record->old_value);

	/* Succeeded: the old value is reported. */
	return 0;
}

/* Makes an observer: its object is the receiver of the callback, and nothing is watched until observe. */
static int
mutation_observer_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct mutation_observer *observer;
	struct mutation_core *core;
	struct vm_object *prototype;
	struct vm_object *wrapper;
	struct vm_cell *roots[3];
	vm_value callback;
	unsigned index;
	unsigned registered;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &callback);

	/* The one argument is the function that receives the records. */
	*result = VM_VALUE_UNDEFINED;
	callback = js_argument(args, count, 0);
	if (!vm_value_is_callable(callback))
		return vm_throw_type_error(realm, "The MutationObserver callback is not a function.");

	/* The callback and the objects made below stay alive across the allocations. */
	window = bind_window_of(realm);
	memset(roots, 0, sizeof(roots));
	registered = 0;
	status = 0;
	for (index = 0; index < 3U; index++) {
		status = vm_heap_add_root(realm->heap, &roots[index]);
		if (status != 0)
			break;
		registered++;
	}

	/* The object is an instance of the interface, or of the subclass that was constructed. */
	if (status == 0) {
		do {
			roots[0] = vm_value_as_cell(callback);
			status = vm_construct_prototype(realm, realm->new_target, window->prototypes[BIND_MUTATION_OBSERVER], &prototype);
			if (status != 0)
				break;
			roots[1] = &prototype->cell;

			/* The core is C memory counted by the observer and its registrations. */
			core = calloc(1, sizeof(*core));
			if (core == NULL) {
				status = ENOMEM;
				break;
			}
			core->references = 1U;
			wb_vector_init(&core->lists, sizeof(struct mutation_list *));

			/* The observer cell, complete before anything else is allocated. */
#if VM_HEAP_NEW
			observer = (struct mutation_observer *)(void *)vm_native_new(realm->heap, &mutation_observer_class, sizeof(*observer));
#else
			observer = vm_heap_alloc(realm->heap, &mutation_observer_type, sizeof(*observer));
#endif
			if (observer == NULL) {
				wb_vector_release(&core->lists);
				free(core);
				status = ENOMEM;
				break;
			}
			observer->core = core;
			core->observer = observer;
			observer->callback = callback;
			observer->owner_global = realm->anchor;
			observer->incumbent = vm_incumbent_realm(realm->heap);
			wb_vector_init(&observer->records, sizeof(vm_value));
			observer->priority = portable_atomic_add_fetch(&mutation_priority_next, 1U, PORTABLE_RELAXED);
			roots[2] = &observer->cell;

			/* The object the script holds. */
			wrapper = vm_object_create(realm->heap, prototype);
			if (wrapper == NULL) {
				status = ENOMEM;
				break;
			}
			wrapper->kind = VM_KIND_PLATFORM;
			wrapper->internal = vm_value_cell(observer);
			wrapper->native_operations = &mutation_observer_native;
			observer->wrapper = wrapper;
			vm_heap_barrier(realm->heap, &observer->cell, wrapper);
			*result = vm_value_cell(wrapper);
		} while (0);
	}

	/* The temporary roots end whether construction finished or failed. */
	while (registered != 0) {
		registered--;
		vm_heap_remove_root(realm->heap, &roots[registered]);
	}

	/* Report why no observer was made. */
	if (status != 0)
		return status;

	/* Succeeded: the new observer. */
	return 0;
}

/* Starts watching a node, or changes the options of an existing registration on it. */
static int
mutation_observer_observe(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct mutation_observer *observer;
	struct mutation_settings settings;
	struct dom_node *node;
	vm_value target;
	vm_value options;
	vm_value filter;
	int status;

	/* Keeps the copied attribute filter array alive while later option getters run. */
	vm_pin_local(realm->heap, &filter);

	/* Reject a borrowed receiver before running any option getter. */
	*result = VM_VALUE_UNDEFINED;
	status = mutation_observer_of(realm, this_value, &observer);
	if (status != 0)
		return status;

	/* Only a Node can be watched. */
	target = js_argument(args, count, 0);
	node = bind_node_of(target);
	if (node == NULL)
		return vm_throw_type_error(realm, "The observation target is not a Node.");

	/* An invalid dictionary changes nothing: the options are read before any registration is touched. */
	options = js_argument(args, count, 1);
	memset(&settings, 0, sizeof(settings));
	status = mutation_options(realm, options, &settings, &filter);
	if (status != 0)
		return status;
	status = mutation_observe(observer, node, &settings);
	if (status != 0)
		return status;

	/* Succeeded: the node is watched with the new options. */
	return 0;
}

/* Registers an observer on a node, replacing the options of its registration there when it has one. */
static int
mutation_observe(
	struct mutation_observer *observer,
	struct dom_node *node,
	const struct mutation_settings *settings)
{
	struct mutation_registration *registrations;
	struct mutation_list *list;
	struct mutation_core *core;
	size_t index;
	uint32_t id;
	int status;

	/* The registration this observer already has on the node, if any. */
	core = observer->core;
	list = (struct mutation_list *)node->observers;
	if (list != NULL) {
		registrations = list->entries.items;
		for (index = 0; index < list->entries.count; index++) {
			if (registrations[index].core == core && !registrations[index].transient)
				break;
		}

		/* A registration that is replaced leaves no transient registration behind (an observer with none has nothing to purge). */
		if (index < list->entries.count) {
			id = registrations[index].id;
			if (core->transient_count != 0U) {
				status = mutation_purge_core(core, MUTATION_PURGE_SOURCE, id);
				if (status != 0)
					return status;
			}

			/* The purge may have moved the registrations of this very list. */
			registrations = list->entries.items;
			for (index = 0; index < list->entries.count; index++) {
				if (registrations[index].core == core && !registrations[index].transient)
					break;
			}
			assert(index < list->entries.count);

			/* The options replace the old ones; a new number tells the old transients apart. */
			core->next_id++;
			registrations[index].id = core->next_id;
			registrations[index].options = settings->options;
			registrations[index].filter = settings->attribute_filter;
			vm_heap_barrier(node->document->heap, &list->cell, settings->attribute_filter);

			/* Succeeded: the registration has the new options. */
			return 0;
		}
	}

	/* A node with no registration of this observer gets one. */
	status = mutation_list_attach(node, &list);
	if (status != 0)
		return status;
	core->next_id++;
	status = mutation_list_add(node->document->heap, list, core, settings->options, settings->attribute_filter, core->next_id, 0, 0);
	if (status != 0)
		return status;

	/* Succeeded: the node is watched. */
	return 0;
}

/* Stops watching every node, and forgets the records that were not delivered. */
static int
mutation_observer_disconnect(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct mutation_observer *observer;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an observer disconnects. */
	*result = VM_VALUE_UNDEFINED;
	status = mutation_observer_of(realm, this_value, &observer);
	if (status != 0)
		return status;

	/* Every registration, the transient ones too, and the queue. */
	status = mutation_purge_core(observer->core, MUTATION_PURGE_ALL, 0);
	if (status != 0)
		return status;
	wb_vector_clear(&observer->records);

	/* Succeeded: the observer watches nothing and holds no record. */
	return 0;
}

/* Hands the waiting records to the script, which empties the queue. */
static int
mutation_observer_take_records(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct mutation_observer *observer;
	struct mutation_record *record;
	struct bind_window *window;
	struct vm_object *wrapper;
	size_t index;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only an observer has records. */
	status = mutation_observer_of(realm, this_value, &observer);
	if (status != 0)
		return status;

	/* Records no script has seen yet are those of the window whose takeRecords gives them, as their array is. */
	window = bind_window_of(realm);
	if (window != NULL && !window->detached) {
		for (index = 0; index < observer->records.count; index++) {
			wrapper = vm_object_of(((vm_value *)observer->records.items)[index]);
			record = (struct mutation_record *)vm_value_as_cell(wrapper->internal);
			vm_object_put_prototype(realm->heap, wrapper, window->prototypes[BIND_MUTATION_RECORD]);
			record->global = realm->anchor;
			vm_heap_barrier(realm->heap, &record->cell, record->global);
		}
	}

	/* The records leave the queue as an array, and nothing is delivered for them later. */
	status = js_builtin_array(realm, observer->records.items, (uint32_t)observer->records.count, result);
	if (status != 0)
		return status;
	wb_vector_clear(&observer->records);

	/* Succeeded: the array of records. */
	return 0;
}

/* Reads the options the observe dictionary spells, in the order WebIDL reads its members. */
static int
mutation_options(
	struct vm_realm *realm,
	vm_value options,
	struct mutation_settings *settings,
	vm_value *filter)
{
	vm_value value;
	int filter_present;
	int old_present;
	int attributes_present;
	int character_present;
	int character_old_present;
	int character_data;
	int character_old_value;
	int attribute_old_value;
	int attributes;
	int child_list;
	int subtree;
	int present;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &options);
	vm_pin_local(realm->heap, &value);

	/* Dictionary members are read in WebIDL lexicographic order, treating undefined as absent. */
	memset(settings, 0, sizeof(*settings));
	status = bind_get_option(realm, options, "attributeFilter", &filter_present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Sequence conversion happens before any later dictionary getter can run. */
	if (filter_present) {
		status = mutation_filter(realm, value, filter);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* A present old-value option also affects the default attributes flag. */
	status = mutation_boolean(realm, options, "attributeOldValue", &old_present, &attribute_old_value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* An explicit attributes value must not be confused with its omitted default. */
	status = mutation_boolean(realm, options, "attributes", &attributes_present, &attributes);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Character data is registered, and its changes make records. */
	status = mutation_boolean(realm, options, "characterData", &character_present, &character_data);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Its dictionary validation follows the same optional-boolean default rule. */
	status = mutation_boolean(realm, options, "characterDataOldValue", &character_old_present, &character_old_value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Child-list registration keeps its ordinary default and scope. */
	status = mutation_boolean(realm, options, "childList", &present, &child_list);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Subtree applies independently to the enabled mutation kinds. */
	status = mutation_boolean(realm, options, "subtree", &present, &subtree);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Presence, including false oldValue and an empty filter, enables an omitted attributes flag. */
	if (!attributes_present && (old_present || filter_present))
		attributes = 1;

	/* Character-data default inference. */
	if (!character_present && character_old_present)
		character_data = 1;

	/* A dictionary with no enabled mutation kind cannot establish an observation. */
	if (!child_list && !attributes && !character_data) {
		status = vm_throw_type_error(realm, "MutationObserver has no enabled mutation type.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Explicitly disabling attributes is incompatible with requesting old attribute values. */
	if (attribute_old_value && !attributes) {
		status = vm_throw_type_error(realm, "attributeOldValue requires attributes.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* A present filter likewise requires attribute observation, even when it is empty. */
	if (filter_present && !attributes) {
		status = vm_throw_type_error(realm, "attributeFilter requires attributes.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The character-data options cannot contradict their own enabled flag. */
	if (character_old_value && !character_data) {
		status = vm_throw_type_error(realm, "characterDataOldValue requires characterData.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The flags become one registration's options. */
	if (child_list)
		settings->options |= MUTATION_CHILD_LIST;
	if (subtree)
		settings->options |= MUTATION_SUBTREE;
	if (attributes)
		settings->options |= MUTATION_ATTRIBUTES;
	if (attribute_old_value)
		settings->options |= MUTATION_ATTRIBUTE_OLD;
	if (character_data)
		settings->options |= MUTATION_CHARACTER_DATA;
	if (character_old_value)
		settings->options |= MUTATION_CHARACTER_OLD;

	/* Succeeded: every flag is valid and the caller still roots the copied sequence. */
	settings->attribute_filter = NULL;
	if (filter_present)
		settings->attribute_filter = &vm_object_of(*filter)->cell;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Converts one optional Boolean without conflating undefined with a present false value. */
static int
mutation_boolean(
	struct vm_realm *realm,
	vm_value options,
	const char *name,
	int *present,
	int *enabled)
{
	vm_value value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* Dictionary lookup runs the actual inherited getter exactly once. */
	*enabled = 0;
	status = bind_get_option(realm, options, name, present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Only a defined member contributes its Boolean conversion. */
	if (*present)
		*enabled = vm_to_boolean(value);

	/* Succeeded: absence and the converted value remain independent outputs. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Copies an iterable sequence while preserving conversion and abrupt completion ordering. */
static int
mutation_filter(
	struct vm_realm *realm,
	vm_value source,
	vm_value *filter)
{
	vm_value array;
	struct vm_string *name;
	vm_value iterator;
	vm_value member;
	uint32_t length;
	int object;
	int done;
	size_t mark;
	int status;

	/* WebIDL sequences require an object before consulting its iterator. */
	object = vm_value_is_object(source);
	if (!object) {
		status = vm_throw_type_error(realm, "attributeFilter must be an iterable object.");
		return status;
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &array);
	vm_pin_local(realm->heap, &iterator);
	vm_pin_local(realm->heap, &member);

	/* Conversion publishes only a private caller-rooted array, never the original sequence. */
	status = vm_iter_start(realm, source, &iterator);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = js_builtin_array(realm, NULL, 0, &array);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Each member becomes a string before the next observable iterator step. */
	for (;;) {
		status = vm_iter_next(realm, iterator, &member, &done);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		if (done)
			break;

		/* A user conversion may allocate, mutate the original sequence, or throw. */
		status = vm_to_string(realm, member, &name);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* The private array uses the VM's bounded integer-index representation. */
		length = vm_object_of(array)->length;
		if (length > INT32_MAX)
			return vm_pin_return(realm->heap, mark, EOVERFLOW);

		/* Store the converted string, not the original mutable member. */
		status = vm_object_define(realm->heap, vm_object_of(array), vm_value_int32((int32_t)length), vm_value_cell(name), VM_PROPERTY_DEFAULT);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the caller owns an independent sequence of converted names. */
	*filter = vm_value_cell(vm_object_of(array));
	return vm_pin_return(realm->heap, mark, 0);
}

/* Orders two observers of an agent by the order they were made in. */
static int
mutation_compare_priority(
	const void *left,
	const void *right)
{
	const struct mutation_observer *first;
	const struct mutation_observer *second;

	/* The older observer sorts first. */
	first = *(struct mutation_observer *const *)left;
	second = *(struct mutation_observer *const *)right;
	if (first->priority < second->priority)
		return -1;
	if (first->priority > second->priority)
		return 1;

	/* Succeeded: observers are never made twice with one number. */
	return 0;
}

/*
 * Finds an observer of the custom elements with records waiting, among the agent's observers; the list is looked
 * through again each time, as a callback may add to it.
 */
static struct mutation_observer *
mutation_reactions_next(
	struct bind_mutation_agent *agent)
{
	struct mutation_observer *observer;
	struct vm_cell **items;
	size_t index;

	items = agent->pending.items;
	for (index = 0; index < agent->pending.count; index++) {
		observer = (struct mutation_observer *)items[index];
		if (observer->custom && observer->records.count != 0)
			return observer;
	}
	return NULL;
}

/*
 * Takes the custom elements' observers that were served off the agent's list, so that they queue no notification
 * of their own; their transient registrations are settled here, as the notification would.  The running
 * notification walks a list of its own, so the list may shrink now.  One whose registrations cannot be settled
 * stays for the notification.
 */
static void
mutation_reactions_settle(
	struct bind_mutation_agent *agent)
{
	struct mutation_observer *observer;
	struct vm_cell **items;
	size_t index;
	size_t kept;
	int settled;

	items = agent->pending.items;
	kept = 0;
	for (index = 0; index < agent->pending.count; index++) {
		observer = (struct mutation_observer *)items[index];
		settled = observer->custom && observer->records.count == 0;
		if (settled && observer->core->transient_count != 0U)
			settled = mutation_purge_core(observer->core, MUTATION_PURGE_TRANSIENT, 0) == 0;
		if (!settled) {
			items[kept++] = items[index];
			continue;
		}
		observer->pending = 0;
	}
	agent->pending.count = kept;
}

/*
 * Delivers the records of the custom elements' observers at the end of the native call that made them, so that
 * the reactions of an element run inside the call that changed it.  After a call that failed (deferred) nothing
 * is run: the notification microtask serves them.
 */
static int
mutation_reactions(
	struct vm_realm *realm,
	void *context,
	int deferred)
{
	struct vm_incumbent_saved saved;
	struct vm_realm *incumbent;
	struct bind_mutation_agent *agent;
	struct bind_window *window;
	struct bind_window *owner;
	struct bind_window *callback;
	struct mutation_observer *observer;
	struct vm_cell *array_root;
	vm_value array;
	vm_value arguments[2];
	vm_value ignored;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	arguments[0] = VM_VALUE_UNDEFINED;
	arguments[1] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, arguments, 2U);
	vm_pin_local(realm->heap, &array);
	vm_pin_local(realm->heap, &ignored);

	(void)context;
	window = bind_window_of(realm);
	if (window == NULL)
		return vm_pin_return(realm->heap, mark, 0);

	/* A call made in a window that never needed the agent's storage delivers what it changed for the others. */
	agent = mutation_agent_of(window);
	if (agent == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	for (;;) {
		observer = mutation_reactions_next(agent);
		if (observer == NULL) {
			if (!deferred)
				mutation_reactions_settle(agent);
			return vm_pin_return(realm->heap, mark, 0);
		}

		/* An observer of a window that is gone or retired delivers nothing. */
		owner = mutation_owner_window(observer);
		if (owner == NULL) {
			wb_vector_clear(&observer->records);
			continue;
		}
		if (deferred) {
			status = mutation_notify_queue(owner);
			return vm_pin_return(realm->heap, mark, status);
		}

		/* The records leave the observer as one array, made in the callback's realm. */
		callback = mutation_callback_window(observer, owner);
		status = js_builtin_array(callback->realm, observer->records.items, (uint32_t)observer->records.count, &array);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		wb_vector_clear(&observer->records);
		array_root = vm_value_as_cell(array);
		status = vm_heap_add_root(realm->heap, &array_root);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		arguments[0] = array;
		arguments[1] = vm_value_cell(observer->wrapper);
		incumbent = observer->incumbent;
		if (incumbent != NULL)
			vm_incumbent_enter(realm->heap, incumbent, &saved);
		status = vm_call(callback->realm, observer->callback, arguments[1], arguments, 2, &ignored);
		if (incumbent != NULL)
			vm_incumbent_leave(realm->heap, &saved);
		vm_heap_remove_root(realm->heap, &array_root);

		/* An exception of the callback is said in its window, and the native call goes on. */
		status = bind_callback_status(callback, status, "a custom element reaction");
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
}
