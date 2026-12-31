/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A frame's session history, kept by its element where no script reaches
 * it: every entry's URL, keys, origin and states.  The document a frame
 * shows gets the entries of its own origin (and those of its own document)
 * as they are, and only an opaque number (the entry's handle) for any
 * other; it hands its own document's entries back when it is left, with the
 * handles of the others, which it can neither read nor forge.  The
 * navigation it leaves for (a new entry, the current one replaced, a reload
 * or a traversal to a handle) is carried out when the next document takes
 * the history: that document's origin and URL make the entry.
 *
 * A top-level window's entries live in its document's prelude.  A document
 * loaded in its place is handed a copy of them, plain items that point into
 * neither window's heap.
 */

#include "bind/internal.h"
#include "image/image.h"
#include "js/builtin.h"
#include "net/net.h"
#include "base/os-system.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The navigation a document left for (bind_session's pending). */
#define SESSION_NONE		0
#define SESSION_PUSH		1
#define SESSION_REPLACE		2
#define SESSION_RELOAD		3
#define SESSION_TRAVERSE	4

/* The most entries a frame's history keeps, and the longest key or id a document may give. */
#define SESSION_MAX		0xffffU
#define SESSION_KEY_MAX		128U

/* What the console is told when a history state cannot be copied, and so is gone. */
#define SESSION_STATE_LOST	"A history state could not be copied and is lost"

/* The most bytes the copy of a top-level window's entries may hold before its states are left out. */
#define SESSION_COPY_MAX	(16U * 1024U * 1024U)

struct session_entry {
	uint32_t handle;
	/* The document the entry belongs to (entries of one document share it). */
	uint64_t doc;
	/* The origin of that document, serialized ("null" for an opaque one, which is no other's). */
	char *origin;
	char *url;
	char *key;
	char *id;
	/* The fragment directive of its URL, which the URL no longer has (NULL: none). */
	char *directive;
	/* The origin the load that made its document was judged from for SameSite cookies (NULL: the embedding document's). */
	char *initiator;
	/* The policies its document took from the one that started its load (bind_csp_carry's lines; NULL: none). */
	char *policies;
	int manual;
	int no_referrer;
	/* Its document came by a form's POST, which a traversal or reload would have to send again. */
	int posted;
	/* Made by pushState(), replaceState() or an intercepted navigation (or a fragment of such an entry), not by its document's request. */
	int rewritten;
	int has_classic;
	int has_state;
	struct bind_tape classic;
	struct bind_tape state;
};

/*
 * A frame's history is shared by its element and, while another agent shows the frame, that agent's frame (refs counts
 * the holds).  Either agent's thread reaches it, so it has a lock of its own, a leaf: nothing else is locked and no
 * page's script runs while it is held.
 */
struct bind_session {
	struct wb_mutex lock;
	unsigned refs;
	/* The document that took the history last: only its window may change it. */
	uint64_t live_doc;
	/* A push the document of another agent left for: the step (the entry it left) that the document taking the history records. */
	int joint_by_taker;
	uint32_t joint_prev;
	struct session_entry *entries;
	size_t count;
	size_t current;
	uint32_t next_handle;
	/* The first handle the document now showing may have reserved (the ones below it were made before it took the history). */
	uint32_t doc_handle_base;
	uint64_t next_doc;
	/* The navigation the frame's document left for: its kind, the entry it makes or goes to, the origin that asked and its state. */
	int pending;
	uint32_t target;
	int no_from;
	char *pending_origin;
	int has_pending_state;
	struct bind_tape pending_state;
	/* The key and id the next new entry takes, made as a document leaves so that its pageswap tells them (NULL: not made). */
	char *next_key;
	char *next_id;
	/* The navigation another window asked of the frame (its location set through a proxy) replaces the entry. */
	int asked_replace;
	/* The origin the frame's load last sent was judged from (NULL: the embedding document's), for the entry its document takes. */
	char *load_initiator;
	/* The URL the document showing has now, its own changes of it too (NULL: not known), for the page that embeds it (under the lock). */
	char *shown_url;
};

/*
 * A top-level window's history entries as they were handed over, for the
 * document loaded in its place: a tape, which points into no heap, whether
 * that window's document had an opaque origin, and the URL of each entry,
 * which the program reads to load the entry it goes to.  urls holds count of
 * the document's own entries, after the first that were cut off (a document
 * hands over at most so many), and current is the one among them the document
 * was at.  Whoever asked for the copy releases it.
 */
struct bind_history_copy {
	struct bind_tape tape;
	int opaque;
	char **urls;
	size_t count;
	size_t current;
	size_t first;
};

static const char *const session_types[] = { "push", "push", "replace", "reload", "traverse" };

static char *session_strdup(const char *text, size_t length);
static struct bind_session *session_of(const struct bind_window *window);
static size_t session_tape_bytes(const struct bind_tape *tape);
static int session_history_write(struct bind_window *window, int states, int side, struct bind_history_copy *copy, int *given, int *has);
static int session_history_copy(struct bind_window *window, int side, struct bind_history_copy **copy);
static int session_history_urls(struct vm_realm *realm, vm_value handed, struct bind_history_copy *copy);
static void session_history_urls_release(struct bind_history_copy *copy);
static int session_string_field(struct vm_realm *realm, vm_value item, int index, size_t max, struct wb_buffer *out);
static void session_make_keys(struct bind_session *session);
static void session_take_keys(struct bind_session *session, struct session_entry *entry);
static int session_pending_record(struct bind_window *window, struct bind_session *session, int kind, const char *url, vm_value *record);
static int session_directive_field(struct vm_realm *realm, vm_value item, int index, char **directive);
static int session_swap_heard(struct bind_window *window);
static int session_current_tape(struct bind_window *window, struct bind_tape *tape, int *has);
static int session_swap_fire(struct bind_window *window, vm_value record, int type, vm_value types, int heard, int *live);
static int session_swap_usable(struct bind_window *window);

static void
session_entry_release(
	struct session_entry *entry)
{
	free(entry->origin);
	free(entry->url);
	free(entry->key);
	free(entry->id);
	free(entry->directive);
	free(entry->initiator);
	free(entry->policies);
	if (entry->has_classic)
		bind_tape_release(&entry->classic);
	if (entry->has_state)
		bind_tape_release(&entry->state);
	memset(entry, 0, sizeof(*entry));
}

static void
session_drop_pending(
	struct bind_session *session)
{
	session->pending = SESSION_NONE;
	session->target = 0;
	session->no_from = 0;
	session->joint_by_taker = 0;
	session->joint_prev = 0;
	session->asked_replace = 0;
	free(session->pending_origin);
	session->pending_origin = NULL;
	if (session->has_pending_state)
		bind_tape_release(&session->pending_state);
	session->has_pending_state = 0;
}

static struct bind_session *
session_create(void)
{
	struct bind_session *session;

	session = calloc(1, sizeof(*session));
	if (session == NULL)
		return NULL;
	if (wb_mutex_init(&session->lock) != 0) {
		free(session);
		return NULL;
	}
	session->next_handle = 1;
	session->refs = 1U;
	return session;
}

/* Lets go of a hold on a session; the last frees it. */
static void
session_release(
	void *pointer)
{
	struct bind_session *session;
	size_t index;

	session = pointer;
	if (session == NULL)
		return;
	if (portable_atomic_sub_fetch(&session->refs, 1U, PORTABLE_ACQ_REL) != 0U)
		return;
	for (index = 0; index < session->count; index++)
		session_entry_release(&session->entries[index]);
	free(session->entries);
	session_drop_pending(session);
	free(session->next_key);
	free(session->next_id);
	free(session->load_initiator);
	free(session->shown_url);
	wb_mutex_destroy(&session->lock);
	free(session);
}

/* Lets go of the history an element keeps (the frame left its document). */
void
bind_session_reset(
	struct dom_element *element)
{
	session_release(element->frame_session);
	element->frame_session = NULL;
	element->frame_session_free = NULL;
}

/*
 * The history an element keeps, made when there is none, for the frame of another agent the element shows; held once
 * more (NULL when it cannot be made).  bind_session_release lets go of that hold.
 */
struct bind_session *
bind_session_share(
	struct dom_element *element)
{
	struct bind_session *session;

	session = element->frame_session;
	if (session == NULL) {
		session = session_create();
		if (session == NULL)
			return NULL;
		element->frame_session = session;
		element->frame_session_free = session_release;
	}
	portable_atomic_fetch_add(&session->refs, 1U, PORTABLE_RELAXED);
	return session;
}

void
bind_session_release(
	struct bind_session *session)
{
	session_release(session);
}

/* A load that brings no document: the navigation its frame's document left for is not carried out. */
void
bind_session_drop_pending(
	struct dom_element *element)
{
	struct bind_session *session;

	session = element->frame_session;
	if (session == NULL)
		return;
	wb_mutex_lock(&session->lock);
	session_drop_pending(session);
	wb_mutex_unlock(&session->lock);
}

/*
 * The frame of another agent an element shows ends while the element stays
 * (its page is put away for the history): that is no navigation, so the
 * document that goes may hand nothing over any more, and a navigation it
 * left for is not carried out.  The document that loads there next is the
 * frame's first one again, which adds no step to the page's history.
 */
void
bind_session_abandon(
	struct dom_element *element)
{
	struct bind_session *session;

	/* A frame without a history has nothing to give up. */
	session = element->frame_session;
	if (session == NULL)
		return;

	/* The document, on its own thread, may still be hearing pagehide: from here on it is no longer the history's. */
	wb_mutex_lock(&session->lock);
	session->live_doc = 0;
	session_drop_pending(session);
	wb_mutex_unlock(&session->lock);
}

/*
 * A navigation of the frame that another window asked for (replace: its location's replace()), or a load from the
 * element's source (0): the frame's document that leaves without handing its history over leaves for that kind.
 */
void
bind_session_ask(
	struct dom_element *element,
	int replace)
{
	struct bind_session *session;

	session = element->frame_session;
	if (session == NULL)
		return;
	wb_mutex_lock(&session->lock);
	session->asked_replace = replace != 0;
	wb_mutex_unlock(&session->lock);
}

/*
 * Takes, once, whether the navigation another window asked of the frame
 * replaces its entry (bind_session_ask): a later one does not inherit it.
 */
int
bind_session_asked_replace(
	struct dom_element *element)
{
	struct bind_session *session;
	int replace;

	/* A frame without a history was asked nothing. */
	session = element->frame_session;
	if (session == NULL)
		return 0;

	/* Reads and clears the answer. */
	wb_mutex_lock(&session->lock);
	replace = session->asked_replace;
	session->asked_replace = 0;
	wb_mutex_unlock(&session->lock);

	/* Succeeded: what was asked. */
	return replace;
}

int
bind_session_pending(
	const struct dom_element *element)
{
	struct bind_session *session;
	int pending;

	session = element->frame_session;
	if (session == NULL)
		return 0;
	wb_mutex_lock(&session->lock);
	pending = session->pending != SESSION_NONE;
	wb_mutex_unlock(&session->lock);
	return pending;
}

/* Tells whether the navigation that waits in the frame is a step in its history. */
int
bind_session_traversing(
	const struct dom_element *element)
{
	struct bind_session *session;
	int traversing;

	session = element->frame_session;
	if (session == NULL)
		return 0;
	wb_mutex_lock(&session->lock);
	traversing = session->pending == SESSION_TRAVERSE;
	wb_mutex_unlock(&session->lock);
	return traversing;
}

/*
 * Writes into out the URL the document an element's frame shows has now,
 * whichever agent runs it: the one it was loaded with, or what it changed it
 * to since.  Returns 0, ENOENT when it is not known, or ENOMEM.
 */
int
bind_session_url(
	struct dom_element *element,
	struct wb_buffer *out)
{
	struct bind_session *session;
	int error;

	/* A frame without a history has no URL to tell. */
	session = element->frame_session;
	if (session == NULL)
		return ENOENT;

	/* Copies the URL, which the frame's thread may change. */
	error = ENOENT;
	wb_mutex_lock(&session->lock);

	if (session->shown_url != NULL)
		error = wb_buffer_append_string(out, session->shown_url);

	wb_mutex_unlock(&session->lock);

	/* Reports an unknown URL or a copy no memory was left for. */
	if (error != 0)
		return error;

	/* Succeeded: the caller has the URL. */
	return 0;
}

/*
 * Keeps the URL the document of a frame's window changed its own to (none is
 * kept when there is no memory for the copy).
 */
void
bind_session_note_url(
	struct bind_window *window,
	const char *url)
{
	struct bind_session *session;

	/* Only a frame's window has a history. */
	session = session_of(window);
	if (session == NULL)
		return;

	/* Replaces the URL kept. */
	wb_mutex_lock(&session->lock);

	free(session->shown_url);
	session->shown_url = session_strdup(url, strlen(url));

	wb_mutex_unlock(&session->lock);
}

static char *
session_strdup(
	const char *text,
	size_t length)
{
	char *copy;

	copy = malloc(length + 1U);
	if (copy == NULL)
		return NULL;
	memcpy(copy, text, length);
	copy[length] = '\0';
	return copy;
}

/* A version 4 UUID, for the keys and ids of the entries the history makes. */
static char *
session_uuid(void)
{
	static const char hex[] = "0123456789abcdef";
	unsigned char bytes[16];
	char text[37];
	unsigned i;
	unsigned at;

	if (wb_os_random(bytes, sizeof(bytes)) != 0)
		return NULL;
	bytes[6] = (unsigned char)((bytes[6] & 0x0fU) | 0x40U);
	bytes[8] = (unsigned char)((bytes[8] & 0x3fU) | 0x80U);
	at = 0;
	for (i = 0; i < 16U; i++) {
		if (i == 4U || i == 6U || i == 8U || i == 10U)
			text[at++] = '-';
		text[at++] = hex[bytes[i] >> 4];
		text[at++] = hex[bytes[i] & 15U];
	}
	return session_strdup(text, at);
}

/* Whether a document of origin may see the entries of another: the same origin, and not an opaque one. */
static int
session_same_origin(
	const char *a,
	const char *b)
{
	return a != NULL && b != NULL && strcmp(a, "null") != 0 && strcmp(a, b) == 0;
}

/* The window that shows the element's document now (none: NULL). */
static struct bind_window *
session_shown_window(
	struct dom_element *element)
{
	const struct vm_realm *context;

	context = (const struct vm_realm *)element->child_context;
	return context != NULL ? context->host : NULL;
}

/* The history of the frame a window's document is in: its element's, or the one the frame of another agent shares (none: NULL). */
static struct bind_session *
session_of(
	const struct bind_window *window)
{
	if (window->frame != NULL)
		return window->frame->frame_session;
	if (window->remote_framed)
		return window->remote_session;
	return NULL;
}

/* The window that may change its frame's history: the frame's current document's, which took it (the session's lock held). */
static struct bind_session *
session_writer(
	struct bind_window *window)
{
	struct bind_session *session;

	session = session_of(window);
	if (session == NULL || window->detached || window->session_doc == 0 || window->session_doc != session->live_doc)
		return NULL;
	if (window->frame != NULL && session_shown_window(window->frame) != window)
		return NULL;
	return session;
}

static int
session_find(
	const struct bind_session *session,
	uint32_t handle,
	size_t *at)
{
	size_t index;

	for (index = 0; index < session->count; index++) {
		if (session->entries[index].handle == handle) {
			*at = index;
			return 1;
		}
	}
	return 0;
}

/* Whether a form's POST brought the document doc to url but for its fragment. */
static int
session_document_posted(
	const struct bind_session *session,
	uint64_t doc,
	const char *url)
{
	size_t length;
	size_t index;
	const struct session_entry *entry;

	length = strcspn(url, "#");
	for (index = 0; index < session->count; index++) {
		entry = &session->entries[index];
		if (entry->doc == doc && entry->posted && strcspn(entry->url, "#") == length && memcmp(entry->url, url, length) == 0)
			return 1;
	}
	return 0;
}

/*
 * The frame's load of url is about to be sent for initiator (NULL: the element's
 * own attributes), posting when posts.  Gives in *judged (the caller frees it;
 * NULL: the embedding document) the origin its SameSite cookies and Sec-Fetch-Site
 * are judged from, which the entry of the document that comes keeps.  A traversal
 * or a reload of the history (url is its entry's, nothing is posted, and the
 * frame's own document or no window asked) is judged as the load that made the
 * entry was.
 */
int
bind_session_load(
	struct dom_element *element,
	const struct bind_origin *initiator,
	const char *url,
	int posts,
	char **judged)
{
	struct bind_session *session;
	const struct session_entry *entry;
	const char *origin;
	size_t at;
	int status;

	/* The frame's history, made now when its first document has not taken it. */
	*judged = NULL;
	session = element->frame_session;
	if (session == NULL) {
		session = session_create();
		if (session == NULL)
			return ENOMEM;
		element->frame_session = session;
		element->frame_session_free = session_release;
	}

	/* The entry a traversal or reload under way goes to, if this load is its. */
	wb_mutex_lock(&session->lock);
	origin = initiator != NULL ? initiator->text : NULL;
	entry = NULL;
	if (session->pending == SESSION_RELOAD && session->current < session->count)
		entry = &session->entries[session->current];
	else if (session->pending == SESSION_TRAVERSE && session_find(session, session->target, &at))
		entry = &session->entries[at];
	if (entry != NULL && !posts && strcmp(entry->url, url) == 0 &&
	    (initiator == NULL || strcmp(initiator->text, session->pending_origin) == 0))
		origin = entry->initiator;

	/* Kept for the document that comes, and given to the sender. */
	free(session->load_initiator);
	session->load_initiator = NULL;
	status = 0;
	if (origin != NULL) {
		session->load_initiator = session_strdup(origin, strlen(origin));
		*judged = session_strdup(origin, strlen(origin));
		if (session->load_initiator == NULL || *judged == NULL)
			status = ENOMEM;
	}
	wb_mutex_unlock(&session->lock);
	return status;
}

/* The document that took the current entry came by the load last sent, which its entry keeps (an initial about:blank was sent none). */
static void
session_keep_initiator(
	struct bind_session *session,
	const char *url)
{
	struct session_entry *entry;

	if (strncmp(url, "about:blank", 11U) == 0 || session->current >= session->count)
		return;
	entry = &session->entries[session->current];
	free(entry->initiator);
	entry->initiator = session->load_initiator;
	session->load_initiator = NULL;
}

/* A state as a tape of plain items, written in the window's heap by the remote prelude; a state that cannot be written is none (*has 0). */
static int
session_tape_of(
	struct vm_realm *realm,
	struct bind_window *window,
	vm_value value,
	struct bind_tape *tape,
	int *has)
{
	const struct bind_tape_item *head;
	size_t mark;
	int stored;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &value);

	*has = 0;
	if (!vm_value_is_object(value))
		return vm_pin_return(realm->heap, mark, 0);
	status = bind_remote_ready(window);
	if (status != 0) {
		if (status == ENOMEM)
			return vm_pin_return(realm->heap, mark, status);
		bind_console(window, BIND_CONSOLE_ERROR, SESSION_STATE_LOST);
		return vm_pin_return(realm->heap, mark, 0);
	}
	bind_tape_init(tape);
	status = bind_remote_write(realm, window, &value, 1, tape);
	head = tape->items.count == 0 ? NULL : wb_vector_at(&tape->items, 0);
	if (status == 0 && (head == NULL || head->type != BIND_TAPE_NUMBER || head->number != 0.0)) {
		bind_port_drop(window, tape);
		status = EINVAL;
	}

	/* A state is stored, which a WebAssembly.Module may not be. */
	stored = bind_tape_stored(tape);
	if (status == 0 && !stored) {
		bind_tape_release(tape);
		status = bind_throw_dom(realm, "DataCloneError",
		    "Failed to execute 'pushState' on 'History': A WebAssembly.Module can not be serialized for storage.");
		return vm_pin_return(realm->heap, mark, status);
	}
	if (status != 0) {
		bind_tape_release(tape);
		if (status == VM_THROWN)
			realm->exception = VM_VALUE_UNDEFINED;
		if (status == ENOMEM)
			return vm_pin_return(realm->heap, mark, status);
		bind_console(window, BIND_CONSOLE_ERROR, SESSION_STATE_LOST);
		return vm_pin_return(realm->heap, mark, 0);
	}
	*has = 1;
	return vm_pin_return(realm->heap, mark, 0);
}

/* A state read back into the window's heap (null for none). */
static int
session_value_of(
	struct vm_realm *realm,
	struct bind_window *window,
	int has,
	const struct bind_tape *tape,
	vm_value *value)
{
	struct vm_cell *root;
	vm_value array;
	vm_value read;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &array);
	vm_pin_local(realm->heap, &read);

	*value = VM_VALUE_NULL;
	if (!has)
		return vm_pin_return(realm->heap, mark, 0);
	status = bind_remote_ready(window);
	if (status != 0) {
		status = status == ENOMEM ? status : 0;
		return vm_pin_return(realm->heap, mark, status);
	}
	status = bind_remote_tape_read(realm, tape, &array);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	root = vm_value_as_cell(array);
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_call(realm, vm_value_cell(window->remote_read), VM_VALUE_UNDEFINED, &array, 1, &read);
	/* The reader gives [value, ports]. */
	if (status == 0 && vm_value_is_object(read))
		status = vm_get(realm, read, vm_value_int32(0), value);
	vm_heap_remove_root(realm->heap, &root);
	if (status == VM_THROWN) {
		realm->exception = VM_VALUE_UNDEFINED;
		*value = VM_VALUE_NULL;
		bind_console(window, BIND_CONSOLE_ERROR, SESSION_STATE_LOST);
		status = 0;
	}
	return vm_pin_return(realm->heap, mark, status);
}

/* The bytes a tape holds: its items, the units of their strings, their blocks and their pictures. */
static size_t
session_tape_bytes(
	const struct bind_tape *tape)
{
	const struct bind_tape_item *item;
	size_t bytes;
	size_t index;

	/* Adds up each item and what it holds. */
	bytes = 0;
	for (index = 0; index < tape->items.count; index++) {
		item = wb_vector_at(&tape->items, index);
		bytes += sizeof(*item);
		if (item->type == BIND_TAPE_STRING)
			bytes += item->length * sizeof(uint16_t);
		else if (item->type == BIND_TAPE_BYTES)
			bytes += item->length;
		if (item->bitmap != NULL)
			bytes += (size_t)item->bitmap->width * (size_t)item->bitmap->height * sizeof(uint32_t);
	}

	/* The size of the copy. */
	return bytes;
}

/*
 * Writes into copy what the window's document hands to one loaded in its place
 * (its joint hook as (9)), with the entries' states when states is nonzero.
 * *given is nonzero when the document handed something over, and *has when
 * copy holds it: a copy that cannot be made or holds too much is left out, the
 * console told.  copy holds something to release only when *has is nonzero.
 * Returns 0, or ENOMEM.
 */
static int
session_history_write(
	struct bind_window *window,
	int states,
	int side,
	struct bind_history_copy *copy,
	int *given,
	int *has)
{
	vm_value arguments[3];
	vm_value handed;
	size_t bytes;
	size_t index;
	size_t mark;
	int object;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &handed);

	/* Asks the document for its entries; an exception of the prelude's is its own, and then nothing is handed. */
	*given = 0;
	*has = 0;
	arguments[0] = vm_value_int32(9);
	arguments[1] = vm_value_boolean(states);
	arguments[2] = vm_value_int32(side);
	status = vm_call(window->realm, vm_value_cell(window->joint_hook), VM_VALUE_UNDEFINED, arguments, 3, &handed);
	if (status == VM_THROWN)
		window->realm->exception = VM_VALUE_UNDEFINED;
	if (status != 0) {
		status = status == ENOMEM ? status : 0;
		return vm_pin_return(window->realm->heap, mark, status);
	}

	/* A document with nothing a new one would lack hands null. */
	object = vm_value_is_object(handed);
	if (!object)
		return vm_pin_return(window->realm->heap, mark, 0);
	*given = 1;

	/* Copies the entries out of the window's heap. */
	status = session_tape_of(window->realm, window, handed, &copy->tape, has);
	if (status != 0)
		return vm_pin_return(window->realm->heap, mark, status);
	if (!*has)
		return vm_pin_return(window->realm->heap, mark, 0);

	/* Their URLs, which the program reads. */
	status = session_history_urls(window->realm, handed, copy);
	if (status != 0) {
		bind_tape_release(&copy->tape);
		*has = 0;
		return vm_pin_return(window->realm->heap, mark, status);
	}

	/* A copy too large is not kept. */
	bytes = session_tape_bytes(&copy->tape);
	for (index = 0; index < copy->count; index++)
		bytes += sizeof(copy->urls[0]) + strlen(copy->urls[index]) + 1U;
	if (bytes > SESSION_COPY_MAX) {
		bind_tape_release(&copy->tape);
		session_history_urls_release(copy);
		*has = 0;
		bind_console(window, BIND_CONSOLE_ERROR, SESSION_STATE_LOST);
	}

	/* Succeeded: the copy, or none. */
	return vm_pin_return(window->realm->heap, mark, 0);
}

/*
 * Reads into copy the URL of each entry of what a document handed over, [the current entry's number among them, the
 * entries, the number of those cut off before them].  A list that cannot be read leaves the copy without URLs.
 * Returns 0, or ENOMEM.
 */
static int
session_history_urls(
	struct vm_realm *realm,
	vm_value handed,
	struct bind_history_copy *copy)
{
	struct wb_buffer text;
	vm_value values[3];
	double current;
	double first;
	double length;
	size_t index;
	size_t mark;
	size_t slot;
	int status;

	/* Keeps in slots what is read after a call that may collect: the list, an entry of it, and a number. */
	mark = vm_pin_enter(realm->heap);
	for (slot = 0; slot < 3U; slot++)
		values[slot] = VM_VALUE_UNDEFINED;
	vm_pin_argument(realm->heap, &handed);
	vm_pin_local_values(realm->heap, values, 3U);

	/* The current entry's number, the entries and the number cut off. */
	current = 0.0;
	first = 0.0;
	length = 0.0;
	status = vm_get(realm, handed, vm_value_int32(0), &values[2]);
	if (status == 0)
		status = vm_to_number(realm, values[2], &current);
	if (status == 0)
		status = vm_get(realm, handed, vm_value_int32(1), &values[0]);
	if (status == 0)
		status = vm_get(realm, handed, vm_value_int32(2), &values[2]);
	if (status == 0)
		status = vm_to_number(realm, values[2], &first);
	if (status == 0)
		status = vm_get(realm, values[0], vm_value_cell(vm_atom_from_ascii(realm->heap, "length")), &values[2]);
	if (status == 0)
		status = vm_to_number(realm, values[2], &length);
	if (status == 0 && !(length >= 1.0 && length <= (double)SESSION_MAX && current >= 0.0 && current < length && first >= 0.0))
		status = EINVAL;

	/* The URL of each entry. */
	wb_buffer_init(&text);
	if (status == 0) {
		copy->urls = calloc((size_t)length, sizeof(copy->urls[0]));
		if (copy->urls == NULL)
			status = ENOMEM;
	}
	for (index = 0; status == 0 && index < (size_t)length; index++) {
		status = vm_get(realm, values[0], vm_value_int32((int32_t)index), &values[1]);
		if (status == 0)
			status = session_string_field(realm, values[1], 0, 0, &text);
		if (status == 0) {
			copy->urls[index] = session_strdup(wb_buffer_string(&text), text.length);
			if (copy->urls[index] == NULL)
				status = ENOMEM;
		}
		if (status == 0)
			copy->count = index + 1U;
	}
	wb_buffer_release(&text);

	/* Without them the copy still holds the entries. */
	if (status != 0) {
		if (status == VM_THROWN)
			realm->exception = VM_VALUE_UNDEFINED;
		session_history_urls_release(copy);
		if (status != ENOMEM)
			status = 0;
		return vm_pin_return(realm->heap, mark, status);
	}
	copy->current = (size_t)current;
	copy->first = (size_t)first;

	/* Succeeded: the copy knows its entries' URLs. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Lets go of the URLs of a copy. */
static void
session_history_urls_release(
	struct bind_history_copy *copy)
{
	size_t index;

	/* Each URL, then the list. */
	for (index = 0; index < copy->count; index++)
		free(copy->urls[index]);
	free(copy->urls);
	copy->urls = NULL;
	copy->count = 0;
}

static int
session_string(
	struct vm_realm *realm,
	const char *text,
	vm_value *value)
{
	struct vm_string *string;

	string = vm_string_from_utf8(realm->heap, text, strlen(text));
	if (string == NULL)
		return ENOMEM;
	*value = vm_value_cell(string);
	return 0;
}

/* An entry as the window sees it: [handle, url, key, id, document, manual, noReferrer, classic, state, origin, rewritten, directive]. */
static int
session_entry_value(
	struct vm_realm *realm,
	struct bind_window *window,
	const struct session_entry *entry,
	vm_value *result)
{
	vm_value fields[12];
	struct vm_cell *root;
	unsigned index;
	size_t mark;
	size_t slot;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	for (slot = 0; slot < 12U; slot++)
		fields[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, fields, 12U);

	for (index = 0; index < 12U; index++)
		fields[index] = VM_VALUE_UNDEFINED;
	status = js_builtin_array(realm, fields, 12, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	root = vm_value_as_cell(*result);
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	fields[0] = vm_value_number((double)entry->handle);
	status = session_string(realm, entry->url, &fields[1]);
	if (status == 0)
		status = vm_set(realm, *result, vm_value_int32(1), fields[1], 1);
	if (status == 0)
		status = session_string(realm, entry->key, &fields[2]);
	if (status == 0)
		status = vm_set(realm, *result, vm_value_int32(2), fields[2], 1);
	if (status == 0)
		status = session_string(realm, entry->id, &fields[3]);
	if (status == 0)
		status = vm_set(realm, *result, vm_value_int32(3), fields[3], 1);
	if (status == 0)
		status = session_value_of(realm, window, entry->has_classic, &entry->classic, &fields[7]);
	if (status == 0)
		status = vm_set(realm, *result, vm_value_int32(7), fields[7], 1);
	if (status == 0)
		status = session_value_of(realm, window, entry->has_state, &entry->state, &fields[8]);
	if (status == 0)
		status = vm_set(realm, *result, vm_value_int32(8), fields[8], 1);
	if (status == 0)
		status = session_string(realm, entry->origin, &fields[9]);
	if (status == 0)
		status = vm_set(realm, *result, vm_value_int32(9), fields[9], 1);
	if (status == 0)
		status = vm_set(realm, *result, vm_value_int32(0), fields[0], 1);
	if (status == 0)
		status = vm_set(realm, *result, vm_value_int32(4), vm_value_number((double)entry->doc), 1);
	if (status == 0)
		status = vm_set(realm, *result, vm_value_int32(5), vm_value_boolean(entry->manual), 1);
	if (status == 0)
		status = vm_set(realm, *result, vm_value_int32(6), vm_value_boolean(entry->no_referrer), 1);
	if (status == 0)
		status = vm_set(realm, *result, vm_value_int32(10), vm_value_boolean(entry->rewritten), 1);

	/* The directive the document was loaded with, or none. */
	fields[11] = VM_VALUE_NULL;
	if (status == 0 && entry->directive != NULL)
		status = session_string(realm, entry->directive, &fields[11]);
	if (status == 0)
		status = vm_set(realm, *result, vm_value_int32(11), fields[11], 1);
	vm_heap_remove_root(realm->heap, &root);
	return vm_pin_return(realm->heap, mark, status);
}

/* Whether a document (its origin and its document's number) is shown an entry: one of its own document, or of its origin. */
static int
session_shown(
	const struct session_entry *entry,
	const char *origin,
	uint64_t doc)
{
	return entry->doc == doc || session_same_origin(origin, entry->origin);
}

/* A new entry of a document: a new handle unless one is given, new keys. */
static int
session_entry_make(
	struct bind_session *session,
	uint32_t handle,
	uint64_t doc,
	const char *origin,
	const char *url,
	struct session_entry *entry)
{
	memset(entry, 0, sizeof(*entry));
	entry->handle = handle != 0 ? handle : session->next_handle++;
	entry->doc = doc;
	entry->origin = session_strdup(origin, strlen(origin));
	entry->url = session_strdup(url, strlen(url));
	entry->key = session_uuid();
	entry->id = session_uuid();
	if (entry->origin == NULL || entry->url == NULL || entry->key == NULL || entry->id == NULL) {
		session_entry_release(entry);
		return ENOMEM;
	}
	return 0;
}

static int
session_append(
	struct bind_session *session,
	struct session_entry *entry)
{
	struct session_entry *grown;

	if (session->count >= SESSION_MAX)
		return ENOSPC;
	grown = realloc(session->entries, (session->count + 1U) * sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;
	session->entries = grown;
	session->entries[session->count++] = *entry;
	memset(entry, 0, sizeof(*entry));
	return 0;
}

/* Makes the key and id the next new entry takes, unless they are made already (one that cannot be made is left out). */
static void
session_make_keys(
	struct bind_session *session)
{
	if (session->next_key == NULL)
		session->next_key = session_uuid();
	if (session->next_id == NULL)
		session->next_id = session_uuid();
}

/* Gives a new entry the key and id made as the document before it left, when they were. */
static void
session_take_keys(
	struct bind_session *session,
	struct session_entry *entry)
{
	if (session->next_key != NULL) {
		free(entry->key);
		entry->key = session->next_key;
		session->next_key = NULL;
	}
	if (session->next_id != NULL) {
		free(entry->id);
		entry->id = session->next_id;
		session->next_id = NULL;
	}
}

/*
 * The document that loads in the frame takes the history: the navigation the document before it left for makes
 * or picks its entry (none left: a history of its entry alone), which gets the document's origin and URL.  joint is
 * the step the document records when a document of another agent left for a push (the entry it left, the entry made;
 * 0 for none).  The session's lock is held.
 */
static int
session_commit(
	struct bind_session *session,
	const char *origin,
	const char *url,
	uint64_t *doc,
	struct session_entry *from,
	int *type,
	uint32_t *joint)
{
	struct session_entry made;
	struct session_entry *entry;
	size_t at;
	size_t index;
	int same;
	int status;

	*type = SESSION_PUSH;
	joint[0] = 0;
	joint[1] = 0;
	memset(from, 0, sizeof(*from));
	if (session->pending == SESSION_NONE || session->count == 0 ||
	    (session->pending == SESSION_TRAVERSE && !session_find(session, session->target, &at))) {
		/* The first document takes the place of the frame's initial about:blank. */
		*type = SESSION_REPLACE;
		for (index = 0; index < session->count; index++)
			session_entry_release(&session->entries[index]);
		session->count = 0;
		session->current = 0;
		session_drop_pending(session);
		status = session_entry_make(session, 0, ++session->next_doc, origin, url, &made);
		if (status == 0)
			status = session_append(session, &made);
		if (status != 0)
			return status;
		session_keep_initiator(session, url);
		*doc = session->entries[0].doc;
		return 0;
	}
	*type = session->pending;
	same = session_same_origin(origin, session->pending_origin);
	if (!session->no_from)
		from->handle = session->entries[session->current].handle;
	switch (session->pending) {
	case SESSION_PUSH:
		for (index = session->current + 1U; index < session->count; index++)
			session_entry_release(&session->entries[index]);
		session->count = session->current + 1U;
		status = session_entry_make(session, session->target, ++session->next_doc, origin, url, &made);
		if (status == 0)
			session_take_keys(session, &made);
		if (status == 0 && same && session->has_pending_state) {
			made.state = session->pending_state;
			made.has_state = 1;
			session->has_pending_state = 0;
		}
		if (status == 0)
			status = session_append(session, &made);
		if (status != 0)
			return status;
		session->current = session->count - 1U;
		if (session->joint_by_taker) {
			joint[0] = session->joint_prev;
			joint[1] = session->entries[session->current].handle;
		}
		break;
	case SESSION_REPLACE:
		status = session_entry_make(session, session->target, ++session->next_doc, origin, url, &made);
		if (status != 0)
			return status;
		session_take_keys(session, &made);
		entry = &session->entries[session->current];
		if (session_same_origin(origin, entry->origin)) {
			free(made.key);
			made.key = session_strdup(entry->key, strlen(entry->key));
			if (made.key == NULL) {
				session_entry_release(&made);
				return ENOMEM;
			}
		}
		if (same && session->has_pending_state) {
			made.state = session->pending_state;
			made.has_state = 1;
			session->has_pending_state = 0;
		}
		/* The entry replaced is the one the activation comes from. */
		*from = *entry;
		if (session->no_from)
			session_entry_release(from);
		*entry = made;
		break;
	case SESSION_RELOAD:
	case SESSION_TRAVERSE:
		if (session->pending == SESSION_TRAVERSE)
			session_find(session, session->target, &session->current);
		entry = &session->entries[session->current];
		if (session->pending == SESSION_RELOAD && same && session->has_pending_state) {
			if (entry->has_state)
				bind_tape_release(&entry->state);
			entry->state = session->pending_state;
			entry->has_state = 1;
			session->has_pending_state = 0;
		}
		/* An entry whose document comes back with another origin is that origin's own: nothing of the one before. */
		if (!session_same_origin(origin, entry->origin)) {
			uint32_t handle;

			handle = entry->handle;
			session_entry_release(entry);
			status = session_entry_make(session, handle, ++session->next_doc, origin, url, entry);
			if (status != 0)
				return status;
		} else {
			free(entry->url);
			entry->url = session_strdup(url, strlen(url));
			if (entry->url == NULL)
				return ENOMEM;
		}
		break;
	}
	session_drop_pending(session);
	session_keep_initiator(session, url);
	*doc = session->entries[session->current].doc;
	return 0;
}

/*
 * historyTake(): the frame's history as this window's document sees it, once, when the document is loaded:
 * [type, current, entries, from, joint], where an entry the document may see is [handle, url, key, id, document,
 * manual, noReferrer, classic, state, origin, rewritten] and any other is its handle alone; from is the entry the frame left
 * (an entry, a handle when it is still listed, or null); joint is [the entry a document of another agent left, the
 * entry made] when the document is to record that push as a step, else null.  Null for a window that is not a
 * frame's (a frame of another agent takes it when it is attached to the history, bind_session_attach).
 */
static int
session_take(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_element *element;
	struct bind_session *session;
	struct session_entry from;
	struct wb_buffer url;
	vm_value parts[5];
	vm_value list;
	vm_value item;
	vm_value pair[2];
	const char *origin;
	uint64_t doc;
	uint32_t joint[2];
	size_t index;
	size_t at;
	int type;
	size_t slot;
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	if (window->detached || window->session_doc != 0)
		return 0;
	element = window->frame;
	if (element != NULL) {
		session = element->frame_session;
		if (session == NULL) {
			session = session_create();
			if (session == NULL)
				return ENOMEM;
			element->frame_session = session;
			element->frame_session_free = session_release;
		}
	} else if (window->remote_framed && window->remote_session != NULL) {
		session = window->remote_session;
	} else {
		return 0;
	}

	/* The entry of this document, by its origin and URL. */
	origin = bind_window_origin(window)->text;
	wb_buffer_init(&url);
	status = bind_document_url(window->document, 0, &url);
	if (status != 0) {
		wb_buffer_release(&url);
		return status;
	}

	/* The history is read and written under its lock, which no script of the page runs in (this document has none yet). */
	wb_mutex_lock(&session->lock);
	status = session_commit(session, origin, wb_buffer_string(&url), &doc, &from, &type, joint);

	/* The page that embeds the frame reads the document's URL here (NULL when no memory is left for it). */
	if (status == 0) {
		free(session->shown_url);
		session->shown_url = session_strdup(wb_buffer_string(&url), url.length);
	}

	wb_buffer_release(&url);
	if (status != 0) {
		wb_mutex_unlock(&session->lock);
		session_entry_release(&from);
		return status;
	}
	window->session_doc = doc;
	session->live_doc = doc;
	session->doc_handle_base = session->next_handle;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &item);
	vm_pin_local(realm->heap, &list);
	for (slot = 0; slot < 5U; slot++)
		parts[slot] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, parts, 5U);

	/* What the document sees of it. */
	status = js_builtin_array(realm, NULL, 0, &list);
	for (index = 0; status == 0 && index < session->count; index++) {
		if (session_shown(&session->entries[index], origin, doc))
			status = session_entry_value(realm, window, &session->entries[index], &item);
		else
			item = vm_value_number((double)session->entries[index].handle);
		if (status == 0)
			status = vm_set(realm, list, vm_value_int32((int32_t)index), item, 1);
	}
	parts[0] = VM_VALUE_NULL;
	parts[3] = VM_VALUE_NULL;
	parts[4] = VM_VALUE_NULL;
	if (status == 0)
		status = session_string(realm, session_types[type], &parts[0]);
	if (status == 0 && from.handle != 0) {
		if (from.url == NULL) {
			/* Still listed: the document finds it by its handle (when it may see it). */
			if (session_find(session, from.handle, &at) && session_shown(&session->entries[at], origin, 0))
				parts[3] = vm_value_number((double)from.handle);
		} else if (session_same_origin(origin, from.origin)) {
			status = session_entry_value(realm, window, &from, &parts[3]);
		}
	}
	if (status == 0 && joint[1] != 0) {
		pair[0] = vm_value_number((double)joint[0]);
		pair[1] = vm_value_number((double)joint[1]);
		status = js_builtin_array(realm, pair, 2, &parts[4]);
	}
	parts[1] = vm_value_number((double)session->current);
	parts[2] = list;
	if (status == 0)
		status = js_builtin_array(realm, parts, 5, result);
	wb_mutex_unlock(&session->lock);
	session_entry_release(&from);
	if (status != 0 && status != ENOMEM) {
		if (status == VM_THROWN)
			realm->exception = VM_VALUE_UNDEFINED;
		*result = VM_VALUE_NULL;
		status = 0;
	}
	return status;
}

/* A number argument as a handle (0: none). */
static uint32_t
session_handle_of(
	vm_value value)
{
	double number;

	if (!vm_value_is_number(value))
		return 0;
	number = vm_value_as_number(value);
	if (!(number >= 1.0 && number <= 4294967295.0) || number != (double)(uint32_t)number)
		return 0;
	return (uint32_t)number;
}

static int
session_string_field(
	struct vm_realm *realm,
	vm_value item,
	int index,
	size_t max,
	struct wb_buffer *out)
{
	vm_value value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* Reads the string element and encodes its validated UTF-8 bytes into out. */
	wb_buffer_clear(out);
	status = vm_get(realm, item, vm_value_int32(index), &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!vm_value_is_string(value))
		return vm_pin_return(realm->heap, mark, EINVAL);
	status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(value), out);
	if (status == 0 && max != 0 && out->length > max)
		status = EINVAL;

	/* Reports whether the field string was extracted within the length limit. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Whether a document of url may have an entry of target (its origin and credentials, as pushState asks). */
static int
session_rewritable(
	const char *document,
	const char *target)
{
	struct net_url from;
	struct net_url to;
	int ok;

	if (net_url_parse(document, strlen(document), NULL, &from) != 0)
		return 0;
	ok = 0;
	if (net_url_parse(target, strlen(target), NULL, &to) == 0) {
		ok = net_url_rewritable(&from, &to);
		net_url_release(&to);
	}
	net_url_release(&from);
	return ok;
}

static int
session_handle_compare(
	const void *left,
	const void *right)
{
	uint32_t a;
	uint32_t b;

	a = *(const uint32_t *)left;
	b = *(const uint32_t *)right;
	return a < b ? -1 : a > b;
}

/* One item of the entries a document hands back: a handle, or an entry of its own document read into item. */
struct session_item {
	uint32_t handle;
	int own;
	struct session_entry entry;
};

static void
session_items_release(
	struct session_item *items,
	size_t count)
{
	size_t index;

	for (index = 0; index < count; index++)
		session_entry_release(&items[index].entry);
	free(items);
}

/*
 * historyLeave(type, entries, current, state, target, noFrom): the document hands back the history as it is now
 * (a handle for an entry of another document, [handle, url, key, id, manual, noReferrer, classic, state, ofRequest, directive]
 * for one of its own) and the navigation it leaves for (type, the navigation's state, the handle a traversal goes to, and
 * whether the entry it leaves is none an activation names).  Gives the handle of the entry a push or a replacement
 * makes (1 for the others), 0 when refused.  An entry of another document keeps what the frame holds, and its own
 * document's entries take its origin; the handles must come in the frame's order, each once.
 */
static int
session_leave(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_session *session;
	struct bind_session *writer;
	struct session_item *items;
	struct session_entry *list;
	char *pending_origin;
	uint32_t *reserved;
	struct bind_tape state;
	struct wb_buffer text;
	struct wb_buffer docurl;
	vm_value entries;
	vm_value length_value;
	vm_value item;
	vm_value value;
	const char *origin;
	double length;
	double number;
	size_t total;
	size_t index;
	size_t at;
	size_t current;
	size_t held;
	long last;
	uint32_t target;
	int target_listed;
	int valid;
	int has_state;
	int type;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = vm_value_number(0.0);
	window = bind_window_of(realm);
	session = session_of(window);
	if (session == NULL)
		return 0;
	wb_mutex_lock(&session->lock);
	writer = session_writer(window);
	wb_mutex_unlock(&session->lock);
	if (writer == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	vm_pin_local(realm->heap, &entries);
	vm_pin_local(realm->heap, &item);
	vm_pin_local(realm->heap, &length_value);
	vm_pin_local(realm->heap, &value);

	/* The kind of navigation. */
	wb_buffer_init(&text);
	type = SESSION_NONE;
	if (vm_value_is_string(js_argument(args, count, 0)) &&
	    vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(js_argument(args, count, 0)), &text) == 0) {
		for (index = 1; index < sizeof(session_types) / sizeof(session_types[0]); index++)
			if (strcmp(wb_buffer_string(&text), session_types[index]) == 0)
				type = (int)index;
	}
	wb_buffer_release(&text);
	entries = js_argument(args, count, 1);
	if (type == SESSION_NONE || !vm_value_is_object(entries) || !vm_value_is_number(js_argument(args, count, 2)))
		return 0;
	number = vm_value_as_number(js_argument(args, count, 2));
	target = session_handle_of(js_argument(args, count, 4));
	if (type == SESSION_TRAVERSE && target == 0)
		return 0;

	/* Everything is read (the document's script may run while its states are written) before the frame's history changes. */
	status = vm_get(realm, entries, vm_value_cell(vm_atom_from_ascii(realm->heap, "length")), &length_value);
	if (status == 0)
		status = vm_to_number(realm, length_value, &length);
	if (status != 0)
		goto thrown;
	if (!(length >= 1.0 && length <= (double)SESSION_MAX) || !(number >= 0.0 && number < length) || number != (double)(size_t)number)
		return 0;
	total = (size_t)length;
	current = (size_t)number;
	items = calloc(total, sizeof(*items));
	if (items == NULL)
		return ENOMEM;
	has_state = 0;
	wb_buffer_init(&text);
	for (index = 0; index < total && status == 0; index++) {
		status = vm_get(realm, entries, vm_value_int32((int32_t)index), &item);
		if (status != 0)
			break;
		if (vm_value_is_number(item)) {
			items[index].handle = session_handle_of(item);
			if (items[index].handle == 0)
				status = EINVAL;
			continue;
		}
		if (!vm_value_is_object(item)) {
			status = EINVAL;
			break;
		}
		items[index].own = 1;
		status = vm_get(realm, item, vm_value_int32(0), &value);
		if (status == 0) {
			items[index].handle = session_handle_of(value);
			if (items[index].handle == 0)
				status = EINVAL;
		}
		if (status == 0) {
			status = session_string_field(realm, item, 1, 0, &text);
			if (status == 0) {
				items[index].entry.url = session_strdup(wb_buffer_string(&text), text.length);
				if (items[index].entry.url == NULL)
					status = ENOMEM;
			}
		}
		if (status == 0) {
			status = session_string_field(realm, item, 2, SESSION_KEY_MAX, &text);
			if (status == 0) {
				items[index].entry.key = session_strdup(wb_buffer_string(&text), text.length);
				if (items[index].entry.key == NULL)
					status = ENOMEM;
			}
		}
		if (status == 0) {
			status = session_string_field(realm, item, 3, SESSION_KEY_MAX, &text);
			if (status == 0) {
				items[index].entry.id = session_strdup(wb_buffer_string(&text), text.length);
				if (items[index].entry.id == NULL)
					status = ENOMEM;
			}
		}
		if (status == 0)
			status = vm_get(realm, item, vm_value_int32(4), &value);
		if (status == 0) {
			items[index].entry.manual = value == VM_VALUE_TRUE;
			status = vm_get(realm, item, vm_value_int32(5), &value);
		}
		if (status == 0) {
			items[index].entry.no_referrer = value == VM_VALUE_TRUE;
			status = vm_get(realm, item, vm_value_int32(6), &value);
		}
		if (status == 0)
			status = session_tape_of(realm, window, value, &items[index].entry.classic, &items[index].entry.has_classic);
		if (status == 0)
			status = vm_get(realm, item, vm_value_int32(7), &value);
		if (status == 0)
			status = session_tape_of(realm, window, value, &items[index].entry.state, &items[index].entry.has_state);
		if (status == 0)
			status = vm_get(realm, item, vm_value_int32(8), &value);
		if (status == 0)
			items[index].entry.rewritten = value != VM_VALUE_TRUE;
		if (status == 0)
			status = session_directive_field(realm, item, 9, &items[index].entry.directive);
	}
	wb_buffer_release(&text);
	if (status == 0 && type != SESSION_TRAVERSE)
		status = session_tape_of(realm, window, js_argument(args, count, 3), &state, &has_state);
	if (status != 0) {
		session_items_release(items, total);
		if (has_state)
			bind_tape_release(&state);
		goto thrown;
	}

	/* Each entry: one of another document as the frame holds it, one of this document with this document's origin. */
	origin = bind_window_origin(window)->text;
	wb_buffer_init(&docurl);
	status = bind_document_url(window->document, 0, &docurl);
	if (status != 0) {
		wb_buffer_release(&docurl);
		goto refused;
	}

	/* The script that wrote the states may have taken the window out of its frame, or navigated it. */
	wb_mutex_lock(&session->lock);
	if (session_writer(window) == NULL) {
		wb_buffer_release(&docurl);
		goto refused_locked;
	}
	/* A navigation left for earlier is not carried out, whatever becomes of this one. */
	session_drop_pending(session);
	reserved = calloc(total, sizeof(*reserved));
	if (reserved == NULL) {
		wb_buffer_release(&docurl);
		wb_mutex_unlock(&session->lock);
		session_items_release(items, total);
		if (has_state)
			bind_tape_release(&state);
		return ENOMEM;
	}
	held = 0;
	target_listed = 0;
	last = -1;
	for (index = 0; index < total; index++) {
		if (items[index].handle == target)
			target_listed = 1;
		if (session_find(session, items[index].handle, &at)) {
			if ((long)at <= last || (items[index].own && session->entries[at].doc != window->session_doc))
				break;
			last = (long)at;
		} else if (!items[index].own || items[index].handle < session->doc_handle_base || items[index].handle >= session->next_handle) {
			break;
		} else {
			reserved[held++] = items[index].handle;
		}
		if (items[index].own && !session_rewritable(wb_buffer_string(&docurl), items[index].entry.url))
			break;
	}
	wb_buffer_release(&docurl);
	valid = index == total;
	if (valid) {
		/* A handle the document reserved is made into one entry only. */
		qsort(reserved, held, sizeof(*reserved), session_handle_compare);
		for (index = 1; index < held; index++)
			if (reserved[index] == reserved[index - 1])
				valid = 0;
	}
	free(reserved);
	if (!valid || !items[current].own || (type == SESSION_TRAVERSE && !target_listed))
		goto refused_locked;
	list = calloc(total, sizeof(*list));
	if (list == NULL) {
		wb_mutex_unlock(&session->lock);
		session_items_release(items, total);
		if (has_state)
			bind_tape_release(&state);
		return ENOMEM;
	}
	/* Whatever can fail comes before the frame's history changes. */
	pending_origin = session_strdup(origin, strlen(origin));
	if (pending_origin == NULL)
		status = ENOMEM;
	for (index = 0; index < total && status == 0; index++) {
		if (items[index].own) {
			items[index].entry.origin = session_strdup(origin, strlen(origin));
			if (items[index].entry.origin == NULL)
				status = ENOMEM;

			/* A new entry (of a fragment or pushState()) came by the load of the document's current one. */
			if (!session_find(session, items[index].handle, &at))
				at = session->current;
			if (status == 0 && session->entries[at].doc == window->session_doc && session->entries[at].initiator != NULL) {
				items[index].entry.initiator = session_strdup(session->entries[at].initiator, strlen(session->entries[at].initiator));
				if (items[index].entry.initiator == NULL)
					status = ENOMEM;
			}

			/* It is under the policies that document took. */
			if (status == 0 && session->entries[at].doc == window->session_doc && session->entries[at].policies != NULL) {
				items[index].entry.policies = session_strdup(session->entries[at].policies, strlen(session->entries[at].policies));
				if (items[index].entry.policies == NULL)
					status = ENOMEM;
			}
		}
	}
	if (status != 0) {
		free(pending_origin);
		free(list);
		wb_mutex_unlock(&session->lock);
		session_items_release(items, total);
		if (has_state)
			bind_tape_release(&state);
		return status;
	}
	/* An entry of the document's own request keeps that a form's POST brought it, as the fragment one it is of it does (asked before any entry moves). */
	for (index = 0; index < total; index++)
		if (items[index].own && !items[index].entry.rewritten)
			items[index].entry.posted = session_document_posted(session, window->session_doc, items[index].entry.url);
	for (index = 0; index < total; index++) {
		if (!items[index].own) {
			session_find(session, items[index].handle, &at);
			list[index] = session->entries[at];
			memset(&session->entries[at], 0, sizeof(session->entries[at]));
			continue;
		}
		list[index] = items[index].entry;
		memset(&items[index].entry, 0, sizeof(items[index].entry));
		list[index].handle = items[index].handle;
		list[index].doc = window->session_doc;
		/* An entry written back under the same URL keeps what brought its document. */
		if (session_find(session, items[index].handle, &at) && strcmp(session->entries[at].url, list[index].url) == 0 && session->entries[at].posted)
			list[index].posted = 1;
	}
	for (index = 0; index < session->count; index++)
		session_entry_release(&session->entries[index]);
	free(session->entries);
	session->entries = list;
	session->count = total;
	session->current = current;

	/* The navigation, carried out when the next document takes the history (a key or id not made now is made then). */
	if (type == SESSION_PUSH || type == SESSION_REPLACE)
		session_make_keys(session);
	session->pending = type;
	session->no_from = js_argument(args, count, 5) == VM_VALUE_TRUE;
	session->pending_origin = pending_origin;
	if (has_state) {
		session->pending_state = state;
		session->has_pending_state = 1;
	}
	if (type == SESSION_TRAVERSE) {
		session->target = target;
		*result = vm_value_number(1.0);
	} else if (type == SESSION_RELOAD) {
		*result = vm_value_number(1.0);
	} else {
		session->target = session->next_handle++;
		*result = vm_value_number((double)session->target);
	}

	/* A push by a frame of another agent is a step of the page's joint history, which the document that takes the history records. */
	if (type == SESSION_PUSH && window->frame == NULL) {
		session->joint_by_taker = 1;
		session->joint_prev = session->entries[current].handle;
	}
	wb_mutex_unlock(&session->lock);
	session_items_release(items, total);
	return 0;

refused_locked:
	wb_mutex_unlock(&session->lock);
refused:
	session_items_release(items, total);
	if (has_state)
		bind_tape_release(&state);
	return 0;

thrown:
	if (status == VM_THROWN) {
		realm->exception = VM_VALUE_UNDEFINED;
		status = 0;
	}
	return status == ENOMEM ? status : 0;
}

/* historyHandle(): a handle for an entry this window's document makes (0 for a window that is not a frame's). */
static int
session_handle(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_session *session;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = vm_value_number(0.0);
	window = bind_window_of(realm);
	session = session_of(window);
	if (session == NULL)
		return 0;
	wb_mutex_lock(&session->lock);
	if (session_writer(window) != NULL)
		*result = vm_value_number((double)session->next_handle++);
	wb_mutex_unlock(&session->lock);
	return 0;
}

/* historyNavigate(handle): points the frame at the URL of its entry of that handle (the document need not know it); whether it was. */
static int
session_navigate(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	const struct bind_window *navigator;
	struct bind_session *session;
	struct wb_buffer referrer;
	char *url;
	char *policies;
	size_t at;
	int found;
	int posted;
	int inherits;
	int copied;
	int started;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = vm_value_boolean(0);
	window = bind_window_of(realm);
	session = session_of(window);
	if (session == NULL)
		return 0;
	wb_mutex_lock(&session->lock);
	url = NULL;
	policies = NULL;
	posted = 0;
	copied = 1;
	found = session_writer(window) != NULL && session_find(session, session_handle_of(js_argument(args, count, 0)), &at);
	if (found) {
		posted = session->entries[at].posted;
		url = session_strdup(session->entries[at].url, strlen(session->entries[at].url));

		/* A URL with no response of its own takes them again; an entry without any takes what the navigation gives. */
		inherits = bind_csp_url_inherits(session->entries[at].url);
		if (inherits && session->entries[at].policies != NULL) {
			policies = session_strdup(session->entries[at].policies, strlen(session->entries[at].policies));
			copied = policies != NULL;
		}
	}
	wb_mutex_unlock(&session->lock);
	if (!found)
		return 0;

	/* A form's POST would have to be sent again, which nothing asks the user about. */
	if (posted) {
		free(url);
		free(policies);
		bind_console(window, BIND_CONSOLE_WARN, "The page a form's POST brought is not asked for again.");
		return 0;
	}
	if (url == NULL || !copied) {
		free(url);
		free(policies);
		return ENOMEM;
	}
	navigator = window;
	if (window->navigation_depth != 0U && window->navigator != NULL)
		navigator = window->navigator;
	started = 0;
	if (window->frame != NULL) {
		status = bind_frame_navigate(window, bind_window_origin(navigator), NULL, 0, url, strlen(url), policies, NULL, &started);
	} else {
		wb_buffer_init(&referrer);
		status = navigator != window ? bind_window_referrer_url(navigator, &referrer) : 0;
		if (status == 0)
			status = bind_window_request_navigation(window, navigator != window ? bind_window_origin(navigator) : NULL,
			    wb_buffer_string(&referrer), navigator != window ? bind_window_referrer_policy(navigator) : 0, url, 0, policies, NULL);
		if (status == 0 && window->navigator_activation)
			window->top_navigation_scripted = 0;
		wb_buffer_release(&referrer);
		started = status == 0;
	}
	free(url);
	free(policies);
	if (status != 0)
		return status;
	*result = vm_value_boolean(started);
	return 0;
}

/*
 * handoverPending(): whether the frame's document has no step left to record: it left for a navigation not carried out yet
 * (handoverClear() drops it), or it goes with its frame.
 */
static int
session_pending_native(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_session *session;
	int pending;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	window = bind_window_of(realm);
	session = session_of(window);
	pending = window->going;
	if (session != NULL && !pending) {
		wb_mutex_lock(&session->lock);
		pending = session->pending != SESSION_NONE;
		wb_mutex_unlock(&session->lock);
	}
	*result = vm_value_boolean(pending);
	return 0;
}

/* handoverReplace(): whether the navigation another window asked of the frame replaces its entry (bind_session_ask). */
static int
session_replace_native(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_session *session;
	int replace;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	session = session_of(bind_window_of(realm));
	replace = 0;
	if (session != NULL) {
		wb_mutex_lock(&session->lock);
		replace = session->asked_replace;
		wb_mutex_unlock(&session->lock);
	}
	*result = vm_value_boolean(replace);
	return 0;
}

static int
session_clear_native(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_session *session;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	session = session_of(window);
	if (session == NULL)
		return 0;
	wb_mutex_lock(&session->lock);
	if (session_writer(window) != NULL)
		session_drop_pending(session);
	wb_mutex_unlock(&session->lock);
	return 0;
}

/*
 * Gives the window of a frame of another agent the history the frame's element keeps (the session is held by the
 * frame, which outlives the window), and has the window's prelude take it, through its joint hook as (3).  An
 * exception the prelude throws is its own; only a lack of memory is reported.
 */
int
bind_session_attach(
	struct bind_window *window,
	struct bind_session *session)
{
	vm_value argument;
	vm_value returned;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &returned);

	window->remote_session = session;
	if (window->detached || window->joint_hook == NULL)
		return vm_pin_return(window->realm->heap, mark, 0);
	argument = vm_value_int32(3);
	status = vm_call(window->realm, vm_value_cell(window->joint_hook), VM_VALUE_UNDEFINED, &argument, 1, &returned);
	if (status == VM_THROWN) {
		window->realm->exception = VM_VALUE_UNDEFINED;
		return vm_pin_return(window->realm->heap, mark, 0);
	}
	status = status == ENOMEM ? status : 0;

	/* Gives the answer back. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/*
 * Copies the history entries of a top-level window's document for the
 * document to be loaded in its place.  *copy is NULL when there is nothing to
 * hand over; the caller releases it with bind_history_copy_release.  Returns
 * 0, or ENOMEM.
 */
int
bind_window_history_copy(
	struct bind_window *window,
	struct bind_history_copy **copy)
{
	/* Every entry. */
	return session_history_copy(window, 0, copy);
}

/*
 * Copies, as bind_window_history_copy does, only the entries of the window's
 * document before its current one (side -1) or after it (side 1), each set with
 * the entry nearest the current one as its current one: *copy is NULL when
 * there are none.
 */
int
bind_window_history_copy_part(
	struct bind_window *window,
	int side,
	struct bind_history_copy **copy)
{
	/* The entries of that side. */
	return session_history_copy(window, side, copy);
}

/* Makes the copy of the window's entries (side as giveHistory takes it). */
static int
session_history_copy(
	struct bind_window *window,
	int side,
	struct bind_history_copy **copy)
{
	struct bind_history_copy *made;
	int given;
	int has;
	int status;

	/* A window that is gone, or has no hook yet, hands nothing. */
	*copy = NULL;
	if (window->detached || window->joint_hook == NULL)
		return 0;

	/* Allocates the copy. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* The entries with their states; a copy that fails is made once more without them, which keeps the rest. */
	status = session_history_write(window, 1, side, made, &given, &has);
	if (status == 0 && given && !has)
		status = session_history_write(window, 0, side, made, &given, &has);

	/* Nothing was copied. */
	if (status != 0 || !has) {
		free(made);
		return status;
	}

	/* Succeeded: the caller owns the copy, which knows whether its origin is an opaque one. */
	made->opaque = window->opaque;
	*copy = made;
	return 0;
}

/*
 * Has the document of a new top-level window, before any of its scripts runs,
 * take the entries copied from the one it is loaded in place of (copy NULL:
 * none).  traverse is nonzero for a step of the history gone to and zero for a
 * reload.  The document is at the entry of number entry among its own (from
 * 0), or at the one the copy was made at when entry is negative or is none of
 * those copied.  whole is zero to take only the current entry's scroll restoration
 * mode, with no entry and no state, and so is it taken when either document
 * has an opaque origin, which is the same as no other document's.  An
 * exception the prelude throws is its own.  Returns 0, or ENOMEM.
 */
int
bind_window_history_adopt(
	struct bind_window *window,
	const struct bind_history_copy *copy,
	int traverse,
	int whole,
	int entry)
{
	vm_value arguments[5];
	vm_value returned;
	size_t mark;
	int at;
	int status;

	/* A window that is gone, or has no hook yet, stays as it is. */
	if (window->detached || window->joint_hook == NULL)
		return 0;

	/* A document of an opaque origin neither hands its entries over nor takes another's. */
	if (copy != NULL && (copy->opaque || window->opaque))
		whole = 0;

	/* The entry asked for, numbered among those copied. */
	at = -1;
	if (copy != NULL && entry >= 0 && (size_t)entry >= copy->first && (size_t)entry - copy->first < copy->count)
		at = (int)((size_t)entry - copy->first);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	arguments[0] = vm_value_int32(10);
	arguments[1] = VM_VALUE_NULL;
	arguments[2] = vm_value_boolean(traverse);
	arguments[3] = vm_value_boolean(whole);
	arguments[4] = vm_value_int32(at);
	vm_pin_local_values(window->realm->heap, arguments, 5U);
	vm_pin_local(window->realm->heap, &returned);

	/* Reads the copy into the new window's heap. */
	status = 0;
	if (copy != NULL)
		status = session_value_of(window->realm, window, 1, &copy->tape, &arguments[1]);

	/* Hands it to the document. */
	if (status == 0)
		status = vm_call(window->realm, vm_value_cell(window->joint_hook), VM_VALUE_UNDEFINED, arguments, 5, &returned);
	if (status == VM_THROWN)
		window->realm->exception = VM_VALUE_UNDEFINED;
	status = status == ENOMEM ? status : 0;

	/* Gives the answer back. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/*
 * Fires pageswap at a window about to be left for next's document: type 0
 * push, 1 replace, 2 reload, 3 traverse.  shared says that the new document
 * is of the same origin and was reached through it alone; only then the event
 * tells where the navigation goes (next is NULL or shared 0 else).  With
 * transition the event gives a view transition of the types, and *live tells
 * whether it was not skipped.  Nothing runs when no listener would hear it, no
 * transition is given and none runs (running) or waits for its capture.
 * Returns 0, ENOMEM or VM_TERMINATED.
 */
int
bind_fire_page_swap(
	struct bind_window *window,
	struct bind_window *next,
	int type,
	int shared,
	struct vm_string *const *types,
	size_t type_count,
	int transition,
	int running,
	int *live)
{
	struct bind_tape tape;
	vm_value record;
	vm_value list;
	size_t mark;
	int heard;
	int usable;
	int has;
	int status;

	/* Nothing hears it, and no view transition is given or to be skipped. */
	*live = 0;
	heard = session_swap_heard(window);
	usable = session_swap_usable(window);
	if (!heard && !(usable && (transition || running || window->rendering_end != NULL)))
		return 0;

	/* The new document's current entry, written out of its heap when it may be told. */
	has = 0;
	status = 0;
	if (heard && shared && next != NULL)
		status = session_current_tape(next, &tape, &has);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &record);
	vm_pin_local(window->realm->heap, &list);
	record = VM_VALUE_NULL;
	list = VM_VALUE_NULL;
	if (transition)
		status = bind_type_list(window, types, type_count, &list);

	/* The entry read back into this window's heap, then the event. */
	if (has) {
		if (status == 0)
			status = session_value_of(window->realm, window, 1, &tape, &record);
		bind_tape_release(&tape);
	}
	if (status == 0)
		status = session_swap_fire(window, record, type, list, heard, live);

	/* Gives the answer back. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/*
 * Writes a window's current entry (its joint hook as (14)) into tape, which is
 * to be released when *has is nonzero: a window that is gone or has no hook,
 * and an entry it cannot give, write none.  Returns 0, or ENOMEM.
 */
static int
session_current_tape(
	struct bind_window *window,
	struct bind_tape *tape,
	int *has)
{
	vm_value operation;
	vm_value record;
	size_t mark;
	int status;

	*has = 0;
	if (window->detached || window->joint_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &record);

	/* An exception of the prelude's is its own, and then nothing is written. */
	operation = vm_value_int32(14);
	status = vm_call(window->realm, vm_value_cell(window->joint_hook), VM_VALUE_UNDEFINED, &operation, 1, &record);
	if (status == VM_THROWN) {
		window->realm->exception = VM_VALUE_UNDEFINED;
		record = VM_VALUE_NULL;
		status = 0;
	}
	if (status == 0)
		status = session_tape_of(window->realm, window, record, tape, has);

	/* Gives the answer back. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/*
 * Fires pageswap at a frame's window about to be left for the response at url:
 * the entry the frame's history makes or goes to for the navigation the
 * document left with, when shared (as bind_fire_page_swap says); a navigation
 * another document asked for is handed over only at its pagehide, and is the
 * push or the replacement it asked for.  Returns 0, ENOMEM or VM_TERMINATED.
 */
int
bind_fire_frame_page_swap(
	struct bind_window *window,
	const char *url,
	int shared)
{
	int live;
	struct bind_session *session;
	vm_value record;
	size_t mark;
	int heard;
	int kind;
	int type;
	int status;

	/* Nothing hears it. */
	heard = session_swap_heard(window);
	if (!heard)
		return 0;

	/* The history the frame's documents share. */
	session = session_of(window);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	vm_pin_local(window->realm->heap, &record);
	record = VM_VALUE_NULL;

	/* The entry of the navigation, read under the history's lock, which no script of the page runs in. */
	type = 0;
	status = 0;
	if (session != NULL) {
		wb_mutex_lock(&session->lock);
		kind = session->pending;
		if (kind == SESSION_NONE)
			kind = session->asked_replace ? SESSION_REPLACE : SESSION_PUSH;
		type = kind - SESSION_PUSH;
		if (shared && session->count != 0)
			status = session_pending_record(window, session, kind, url, &record);
		wb_mutex_unlock(&session->lock);
	}

	/* The event. */
	if (status == 0)
		status = session_swap_fire(window, record, type, VM_VALUE_NULL, 1, &live);

	/* Gives the answer back. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/*
 * Reads an entry's fragment directive, a string (copied) or null (none);
 * anything else is refused.
 */
static int
session_directive_field(
	struct vm_realm *realm,
	vm_value item,
	int index,
	char **directive)
{
	struct wb_buffer text;
	vm_value value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* Null and a missing field are no directive. */
	*directive = NULL;
	status = vm_get(realm, item, vm_value_int32(index), &value);
	if (status != 0 || value == VM_VALUE_NULL || value == VM_VALUE_UNDEFINED)
		return vm_pin_return(realm->heap, mark, status);
	if (!vm_value_is_string(value))
		return vm_pin_return(realm->heap, mark, EINVAL);

	/* A string is copied. */
	wb_buffer_init(&text);
	status = vm_string_to_utf8((const struct vm_string *)vm_value_as_cell(value), &text);
	if (status == 0) {
		*directive = session_strdup(wb_buffer_string(&text), text.length);
		if (*directive == NULL)
			status = ENOMEM;
	}
	wb_buffer_release(&text);

	/* Reports whether the directive was read. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * The record, as session_entry_value gives one, of the entry a navigation of
 * a kind (SESSION_*) makes or goes to, for url of the window's origin; left as it is
 * when the history cannot tell it.  The session's lock is held.
 */
static int
session_pending_record(
	struct bind_window *window,
	struct bind_session *session,
	int kind,
	const char *url,
	vm_value *record)
{
	struct session_entry made;
	const struct session_entry *current;
	const struct session_entry *kept;
	const struct bind_origin *origin;
	const char *key;
	const char *id;
	size_t at;
	int found;
	int status;

	/* The entry the navigation keeps (the current one, or the one gone to). */
	current = &session->entries[session->current];
	kept = current;
	if (kind == SESSION_TRAVERSE) {
		found = session_find(session, session->target, &at);
		if (!found)
			return 0;
		kept = &session->entries[at];
	}

	/* A push's key and id are new, a replacement keeps the key (given empty: its document puts its own), the others keep both. */
	key = kept->key;
	id = kept->id;
	if (kind == SESSION_PUSH || kind == SESSION_REPLACE) {
		session_make_keys(session);
		id = session->next_id;
		key = "";
		if (kind == SESSION_PUSH)
			key = session->next_key;
	}
	if (key == NULL || id == NULL)
		return 0;

	/* A copy of its own, with the state the navigation gives (else the entry's, when it is kept). */
	memset(&made, 0, sizeof(made));
	origin = bind_window_origin(window);
	made.url = session_strdup(url, strlen(url));
	made.origin = session_strdup(origin->text, strlen(origin->text));
	made.key = session_strdup(key, strlen(key));
	made.id = session_strdup(id, strlen(id));
	status = ENOMEM;
	if (made.url != NULL && made.origin != NULL && made.key != NULL && made.id != NULL) {
		if (session->has_pending_state) {
			made.has_state = 1;
			made.state = session->pending_state;
		} else if (kind == SESSION_RELOAD || kind == SESSION_TRAVERSE) {
			made.has_state = kept->has_state;
			made.state = kept->state;
		}

		/* The entry kept has its directive still. */
		if (kind == SESSION_RELOAD || kind == SESSION_TRAVERSE)
			made.directive = kept->directive;
		status = session_entry_value(window->realm, window, &made, record);
	}
	free(made.url);
	free(made.origin);
	free(made.key);
	free(made.id);
	return status;
}

/* Whether a pageswap would be heard: a window that runs script and has a listener. */
static int
session_swap_heard(
	struct bind_window *window)
{
	int usable;
	int listens;

	usable = session_swap_usable(window);
	if (!usable)
		return 0;
	listens = bind_window_listens(window, "pageswap");
	return listens;
}

/* Whether the page's hook may run: a window with one, not gone and not stopped. */
static int
session_swap_usable(
	struct bind_window *window)
{
	int terminated;

	if (window->detached || window->page_hook == NULL)
		return 0;
	terminated = bind_window_was_terminated(window);
	return !terminated;
}

/*
 * Calls the page's hook as (0, record, type, types, heard), then runs the microtasks it queued; an exception of its is
 * reported like a listener's.  *live is what it answers: a view transition was given and not skipped.
 */
static int
session_swap_fire(
	struct bind_window *window,
	vm_value record,
	int type,
	vm_value types,
	int heard,
	int *live)
{
	vm_value arguments[5];
	vm_value returned;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	*live = 0;
	mark = vm_pin_enter(window->realm->heap);
	arguments[0] = vm_value_int32(0);
	arguments[1] = record;
	arguments[2] = vm_value_int32(type);
	arguments[3] = types;
	arguments[4] = vm_value_boolean(heard);
	returned = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, arguments, 5U);
	vm_pin_local(window->realm->heap, &returned);

	status = vm_call(window->realm, vm_value_cell(window->page_hook), VM_VALUE_UNDEFINED, arguments, 5, &returned);
	status = bind_callback_status(window, status, "pageswap");
	if (status == 0)
		*live = vm_to_boolean(returned);
	if (status == 0 && !window->detached)
		status = bind_checkpoint(window);

	/* Gives the answer back. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/* Settles the view transition pageswap gave, as the hook's (3, null, failed), then runs the microtasks that queues. */
int
bind_page_swap_done(
	struct bind_window *window,
	int failed)
{
	vm_value arguments[3];
	vm_value returned;
	size_t mark;
	int usable;
	int status;

	usable = session_swap_usable(window);
	if (!usable)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(window->realm->heap);
	arguments[0] = vm_value_int32(3);
	arguments[1] = VM_VALUE_NULL;
	arguments[2] = vm_value_boolean(failed);
	returned = VM_VALUE_UNDEFINED;
	vm_pin_local_values(window->realm->heap, arguments, 3U);
	vm_pin_local(window->realm->heap, &returned);

	status = vm_call(window->realm, vm_value_cell(window->page_hook), VM_VALUE_UNDEFINED, arguments, 3, &returned);
	status = bind_callback_status(window, status, "a view transition");
	if (status == 0 && !window->detached)
		status = bind_checkpoint(window);

	/* Gives the answer back. */
	return vm_pin_return(window->realm->heap, mark, status);
}

/* Makes a script array of a view transition's types.  0 or ENOMEM. */
int
bind_type_list(
	struct bind_window *window,
	struct vm_string *const *types,
	size_t count,
	vm_value *out)
{
	struct vm_realm *realm;
	vm_value list;
	size_t mark;
	size_t index;
	int status;

	realm = window->realm;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &list);
	list = vm_value_cell(vm_array_create(realm->heap, realm->array_prototype));
	status = list == VM_VALUE_EMPTY ? ENOMEM : 0;
	for (index = 0; status == 0 && index < count; index++)
		status = vm_object_define(realm->heap, vm_object_of(list), vm_value_int32((int32_t)index), vm_value_cell(types[index]), VM_PROPERTY_DEFAULT);
	if (status == 0)
		*out = list;

	/* Gives the answer back. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Lets go of a copy of a window's history entries (NULL: none). */
void
bind_history_copy_release(
	struct bind_history_copy *copy)
{
	/* No copy. */
	if (copy == NULL)
		return;

	/* The tape and the URLs, then the copy. */
	bind_tape_release(&copy->tape);
	session_history_urls_release(copy);
	free(copy);
}

/* Gives the URL of a copied entry, by its number among the document's entries (from 0); NULL when it is none of them, or there is no copy. */
const char *
bind_history_copy_url(
	const struct bind_history_copy *copy,
	uint32_t entry)
{
	/* No copy, or an entry before or after those copied. */
	if (copy == NULL || entry < copy->first || entry - copy->first >= copy->count)
		return NULL;
	return copy->urls[entry - copy->first];
}

/* Gives the number of the entries a copy holds the URLs of (0: none, or no copy). */
uint32_t
bind_history_copy_count(
	const struct bind_history_copy *copy)
{
	/* No copy holds none. */
	if (copy == NULL)
		return 0;
	return (uint32_t)copy->count;
}

/* Tells whether the document the copy was made of was at the entry of that number among its own. */
int
bind_history_copy_current(
	const struct bind_history_copy *copy,
	uint32_t entry)
{
	/* No copy was at any. */
	if (copy == NULL || copy->count == 0)
		return 0;
	if (entry != copy->first + copy->current)
		return 0;
	return 1;
}

/*
 * Keeps, on the entry the window's document took, whether a form's POST brought
 * that document.
 */
void
bind_session_set_posted(
	struct bind_window *window,
	int posted)
{
	struct bind_session *session;

	/* A window without a history has no entry to keep it on. */
	session = session_of(window);
	if (session == NULL || window->session_doc == 0)
		return;

	/* The entry the document took is the current one. */
	wb_mutex_lock(&session->lock);
	if (window->session_doc == session->live_doc && session->current < session->count)
		session->entries[session->current].posted = posted;
	wb_mutex_unlock(&session->lock);
}

/*
 * Keeps, on the entry the window's document took, the policies that document
 * took from the one that started its load (NULL: none), which a traversal back
 * to it gives again.  Returns 0, or ENOMEM.
 */
int
bind_session_set_policies(
	struct bind_window *window,
	const char *policies)
{
	struct bind_session *session;
	char *copy;

	/* A window without a history has no entry to keep them on. */
	session = session_of(window);
	if (session == NULL || window->session_doc == 0)
		return 0;

	/* The entry's own copy, made before the lock is taken. */
	copy = NULL;
	if (policies != NULL) {
		copy = session_strdup(policies, strlen(policies));
		if (copy == NULL)
			return ENOMEM;
	}

	/* The entry the document took is the current one. */
	wb_mutex_lock(&session->lock);
	if (window->session_doc == session->live_doc && session->current < session->count) {
		free(session->entries[session->current].policies);
		session->entries[session->current].policies = copy;
		copy = NULL;
	}
	wb_mutex_unlock(&session->lock);
	free(copy);

	/* Succeeded: the entry holds what its document is under. */
	return 0;
}

/* Tells whether a form's POST brought the document of the window's current entry. */
int
bind_session_is_posted(
	struct bind_window *window)
{
	struct bind_session *session;
	int posted;

	/* A window without a history has none. */
	session = session_of(window);
	if (session == NULL)
		return 0;

	/* The current entry, when it is this document's. */
	posted = 0;
	wb_mutex_lock(&session->lock);
	if (window->session_doc != 0 && window->session_doc == session->live_doc && session->current < session->count)
		posted = session->entries[session->current].posted;
	wb_mutex_unlock(&session->lock);
	return posted;
}

/* Puts the natives of the frame's session history on the prelude's object of natives. */
int
bind_session_install(
	struct vm_realm *realm,
	struct vm_object *natives)
{
	static const struct {
		const char *name;
		unsigned length;
		vm_native native;
	} list[] = {
		{ "historyTake", 0, session_take },
		{ "historyLeave", 6, session_leave },
		{ "historyHandle", 0, session_handle },
		{ "historyNavigate", 1, session_navigate },
		{ "handoverPending", 0, session_pending_native },
		{ "handoverReplace", 0, session_replace_native },
		{ "handoverClear", 0, session_clear_native }
	};
	struct vm_function *function;
	size_t index;
	vm_value natives_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	natives_value = vm_value_cell(natives);
	vm_pin_argument(realm->heap, &natives_value);

	for (index = 0; index < sizeof(list) / sizeof(list[0]); index++) {
		status = js_builtin_function(realm, list[index].name, list[index].length, list[index].native, NULL, &function);
		if (status == 0)
			status = js_builtin_value(realm, vm_object_of(natives_value), list[index].name, vm_value_cell(function), JS_BUILTIN_METHOD);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	return vm_pin_return(realm->heap, mark, 0);
}
