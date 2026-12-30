/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The clients of the helper keiland-pdf (pdf-client.h): one per document,
 * each with a thread of its own, and one table for the whole process.
 *
 * A document's bytes are kept in the browser's memory and sent to a helper
 * each time one is started (a restart, a page brought back, a password
 * typed again).  The helper is started only while the document is visible.
 * A helper that fails or takes too long is ended; a document is restarted
 * twice, the page it was drawing shown plain, and then given up.  A helper
 * that fails while reading a page's links or text costs only those: they are
 * not asked of the document again, and its restarts are not counted.
 * Whatever the helper says is checked against what was asked (protocol.h).  The
 * number of clients is limited, for a page and for the process, since each
 * holds a thread and descriptors even without a helper.
 *
 * The locks: a client's mutex guards what the page's threads and the
 * client's thread share (the requests asked, the answers, the password, the
 * flags and the state).  The table's mutex guards the list of clients and
 * each client's fields named table_*.  Neither is taken while the other is
 * held.  Under a client's mutex only lists are relinked and the wake
 * function is called; under the table's mutex only lists are walked and
 * wakers rung.
 *
 * A client is let go by two: the page's side (wb_pdf_client_detach) and the
 * thread.  The thread frees the bytes, the helper and the lists and then
 * leaves the record in the table's finished list; a later client's thread
 * (or wb_pdf_client_collect) joins it once the page's side has made its last
 * access, and frees it.
 */

#include "pdf/pdf-client.h"

#include "base/os-child.h"
#include "base/os-net.h"
#include "base/os-system.h"
#include "base/os-time.h"
#include "base/thread.h"
#include "userland/desktop/paths.h"
#include "userland/desktop/pdfhelper/protocol.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The helper program. */
#ifndef WB_PDF_HELPER
#define WB_PDF_HELPER	KEILAND_LIBEXECDIR "/keiland-pdf"
#endif

/* Memory sizes: a mebibyte, and what is taken for the machine when it does not say. */
#define CLIENT_MIB		((uint64_t)1024 * 1024)
#define CLIENT_PHYSICAL_GUESS	(1024 * CLIENT_MIB)

/* The limits of the helpers' memory and of the documents' bytes. */
#define CLIENT_MEMORY_MIN	(256 * CLIENT_MIB)
#define CLIENT_MEMORY_MAX	(1024 * CLIENT_MIB)
#define CLIENT_BYTES_MAX	(512 * CLIENT_MIB)

/* The most clients at once: of the process, and of one page. */
#define CLIENT_COUNT_MAX	64U
#define CLIENT_PAGE_COUNT_MAX	32U

/* The other limits. */
#define CLIENT_CHILDREN_MAX	4U
#define CLIENT_PAGE_CHILDREN	3U
#define CLIENT_CPU_SECONDS	600U
#define CLIENT_OPEN_MS		30000U
#define CLIENT_REQUEST_MS	20000U

/* The times a document may be restarted after a failure. */
#define CLIENT_RESTARTS		2U

/* A step of a wait longer than this is taken for a sleep of the machine and not counted. */
#define CLIENT_SLEEP_MS		5000U

/* The helper's scheduling priority. */
#define CLIENT_NICE		10

/* The most bytes of one write, and the answers read in one turn. */
#define CLIENT_WRITE_CHUNK	((size_t)256 * 1024)
#define CLIENT_READ_MESSAGES	4U

/* The requests sent and not answered: one SIZES, one LINKS or TEXT, and a TILE in each slot. */
#define CLIENT_FLIGHT_MAX	(2U + PDFP_SLOTS)

/* The room for the headers to be written: an OPEN with its password, or the requests sent. */
#define CLIENT_OUT_BYTES	(PDFP_HEADER_SIZE * (CLIENT_FLIGHT_MAX + 1U) + PDFP_PASSWORD_MAX)

/* The stack of a client's thread. */
#define CLIENT_STACK_BYTES	((size_t)256 * 1024)

/* The waits for a child that closed its pipe to end by itself, before it is killed. */
#define CLIENT_REAP_WAITS	100
#define CLIENT_REAP_WAIT_MS	5

/*
 * One request of a client, from its asking until its answer is taken: the
 * answer is filled in place, so an answer never fails for lack of memory.
 * It is on exactly one of the asked list, the flight list and the answers
 * list.
 */
struct pdf_request {
	struct pdf_request *next;
	uint32_t kind;			/* PDFP_SIZES, PDFP_TILE, PDFP_LINKS or PDFP_TEXT */
	uint32_t sequence;		/* as sent */
	uint32_t slot;			/* a TILE's, while in flight */
	int retried;			/* sent once again after a helper ran out of memory */
	struct wb_pdf_answer answer;
};

/* A first-in, first-out list of requests. */
struct pdf_queue {
	struct pdf_request *first;
	struct pdf_request *last;
};

/*
 * A document's client.  It lives from wb_pdf_client_create until its thread
 * is joined.  The fields are grouped by what guards them.
 */
struct wb_pdf_client {
	/* Fixed at creation. */
	const void *owner;		/* the page, for the limit of helpers a page runs */
	struct wb_os_waker *waker;	/* rung to make the thread look again */
	struct wb_thread thread;
	struct wb_mutex lock;

	/* Guarded by lock. */
	void (*wake)(void *context);	/* NULL once let go */
	void *wake_context;
	struct pdf_queue asked;
	struct pdf_queue answers;
	char password[WB_PDF_PASSWORD_MAX + 1U];
	int password_given;
	int visible;
	int suspended;
	int detached;
	int state_changed;
	struct wb_pdf_answer state;	/* the last state said (kind STATE) */

	/* Set with atomic operations: the page's side has made its last access. */
	int page_left;

	/* Guarded by the table's mutex. */
	struct wb_pdf_client *table_next;
	uint64_t table_counted;		/* the bytes counted in the table's total */
	uint64_t table_hidden_at;	/* when it was last hidden, a sequence number */
	uint64_t table_suspended_at;	/* when it was last put away, a sequence number */
	int table_has_child;
	int table_visible;
	int table_suspended;
	int table_has_password;
	int table_evict;		/* the helper is asked to end, for another's */
	int table_drop_bytes;		/* the bytes are to be given up */
	int table_lost;			/* and they were: the document has to be loaded again */
	int table_waiting;		/* waits for a helper to end */

	/* The thread's own. */
	struct wb_pdf_limits limits;	/* those in force when the thread started */
	unsigned char *bytes;		/* the document; NULL when it has none or gave it up */
	size_t length;
	int have_bytes;			/* the document is still held (also one of no bytes) */
	struct wb_os_child *child;
	int request_fd;
	int reply_fd;
	int slot_fd;
	unsigned char out[CLIENT_OUT_BYTES];
	size_t out_length;
	size_t out_done;
	size_t body_done;		/* the bytes of the document written */
	int body_pending;		/* 1: the document's bytes are still to be written */
	int writer_gone;		/* 1: the helper stopped reading */
	int open_flight;		/* 1: an OPEN waits for its OPENED */
	uint32_t open_sequence;
	struct pdf_request *flight[CLIENT_FLIGHT_MAX];
	unsigned flight_count;
	unsigned char in_header[PDFP_HEADER_SIZE];
	size_t in_done;
	struct pdfp_message reply;
	unsigned char *payload;		/* room for an answer's payload, grown as answers need */
	size_t payload_room;
	size_t payload_done;
	size_t payload_need;
	uint32_t sequence;
	uint32_t waited_ms;		/* the time the oldest request has had */
	uint64_t last_ms;
	unsigned restarts;
	int terminal;			/* 1: failed for good; requests are answered with nothing */
	int locked;			/* 1: waits for a password */
	char secret[WB_PDF_PASSWORD_MAX + 1U];
	int secret_ready;		/* 1: a password was given and not used yet */
	int sent_password;		/* 1: the running OPEN carried one */
	int opened;			/* 1: the document opened once */
	uint32_t page_count;		/* as shown */
	uint32_t pages_total;		/* as the helper says */
	unsigned char *failed_pages;	/* one bit for each shown page not to be asked again */
	int told_too_many;		/* 1: said it waits for a helper */
	int details_off;		/* 1: a helper failed reading links or text, and they are not asked again */
};

/*
 * The process's clients.  The table's mutex guards every field here and each
 * client's table_* fields.
 */
struct pdf_table {
	struct wb_pdf_client *clients;		/* with a thread that runs */
	struct wb_pdf_client *finished;		/* whose thread ended, not joined yet */
	uint64_t bytes;				/* the documents' bytes of all clients */
	uint64_t order_sequence;		/* orders the hidings and puttings away */
	struct wb_pdf_limits limits;
	int limits_ready;			/* 1 once limits are set */
};

/* The table, made at the first client; zeroed, it holds nothing and no limits. */
static struct pdf_table client_table;

/* The table's mutex. */
static struct wb_static_mutex client_table_lock = WB_STATIC_MUTEX_INIT;

/* The helpers started by the process (atomic). */
static unsigned long client_spawns;

/* The writes made to helpers (atomic). */
static unsigned long client_writes;

/* The waits the clients' threads made (atomic). */
static unsigned long client_waits;

/* Forward declarations. */
static void client_discard(struct wb_pdf_client *client);
static void client_run(void *argument);
static int client_step(struct wb_pdf_client *client);
static void client_prepare(struct wb_pdf_client *client);
static void client_finish(struct wb_pdf_client *client);
static void client_settle(struct wb_pdf_client *client);
static int client_request_settled(struct wb_pdf_client *client, struct pdf_request *request);
static void client_start(struct wb_pdf_client *client);
static int client_wants_child(struct wb_pdf_client *client, int visible, int suspended);
static int client_launch(struct wb_pdf_client *client);
static void client_send_requests(struct wb_pdf_client *client);
static struct pdf_request *client_next_sendable(struct wb_pdf_client *client);
static void client_wait(struct wb_pdf_client *client, int waiting);
static void client_sleep(struct wb_pdf_client *client);
static void client_write(struct wb_pdf_client *client);
static void client_read(struct wb_pdf_client *client);
static int client_message(struct wb_pdf_client *client);
static int client_opened_message(struct wb_pdf_client *client);
static int client_sizes_message(struct wb_pdf_client *client, struct pdf_request *request);
static int client_links_message(struct wb_pdf_client *client, struct pdf_request *request);
static int client_text_message(struct wb_pdf_client *client, struct pdf_request *request);
static int client_ask_details(struct wb_pdf_client *client, uint32_t kind, uint32_t page);
static int client_tile_message(struct wb_pdf_client *client, struct pdf_request *request);
static void client_tick(struct wb_pdf_client *client);
static void client_child_ended(struct wb_pdf_client *client, int ours);
static void client_stop_child(struct wb_pdf_client *client, int kill_first);
static int client_collect_child(struct wb_pdf_client *client, int kill_first, struct wb_os_child_end *end);
static void client_requeue(struct wb_pdf_client *client);
static void client_flight_remove(struct wb_pdf_client *client, unsigned index);
static void client_terminal(struct wb_pdf_client *client, int failure);
static void client_release_bytes(struct wb_pdf_client *client);
static void client_publish(struct wb_pdf_client *client, int state, int failure, int password_wrong);
static void client_answer(struct wb_pdf_client *client, struct pdf_request *request);
static void client_fail_page(struct wb_pdf_client *client, uint32_t page);
static int client_page_failed(const struct wb_pdf_client *client, uint32_t page);
static void client_wipe(void *bytes, size_t length);
static uint64_t client_now_ms(void);
static void queue_push(struct pdf_queue *queue, struct pdf_request *request);
static void queue_push_front(struct pdf_queue *queue, struct pdf_request *request);
static struct pdf_request *queue_pop(struct pdf_queue *queue);
static void queue_unlink(struct pdf_queue *queue, struct pdf_request *before, struct pdf_request *request);
static void queue_free(struct pdf_queue *queue);
static int table_lock(void);
static void table_unlock(void);
static void table_limits_locked(void);
static int table_room_locked(const void *owner);
static void table_add(struct wb_pdf_client *client, uint64_t counted);
static void table_unlink(struct wb_pdf_client *client);
static void table_finished(struct wb_pdf_client *client);
static void table_join_finished(void);
static int table_take_slot(struct wb_pdf_client *client);
static void table_release_slot(struct wb_pdf_client *client);
static void table_ring_waiting_locked(void);
static int table_account(struct wb_pdf_client *client, uint64_t length);
static struct wb_pdf_client *table_oldest_put_away_locked(const struct wb_pdf_client *client);
static void table_drop_count(struct wb_pdf_client *client);

/*
 * Makes the client of a document.
 */
int
wb_pdf_client_create(
	struct wb_buffer *body,
	const void *owner,
	void (*wake)(void *context),
	void *context,
	struct wb_pdf_client **client)
{
	struct wb_pdf_client *made;
	int available;
	int room;
	int error;

	/* Refuses a call that names no body or no place for the client. */
	if (body == NULL || client == NULL)
		return EINVAL;
	*client = NULL;

	/* Without an isolated process there is no client. */
	available = wb_os_child_available();
	if (!available)
		return ENOTSUP;

	/* The record, with nothing open. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->owner = owner;
	made->wake = wake;
	made->wake_context = context;
	made->request_fd = -1;
	made->reply_fd = -1;
	made->slot_fd = -1;

	/* Room for the sizes an answer carries; a longer answer makes more. */
	made->payload_room = PDFP_SIZES_MAX * PDFP_SIZES_ENTRY;
	made->payload = malloc(made->payload_room);
	if (made->payload == NULL) {
		free(made);
		return ENOMEM;
	}

	/* The mutex that guards what the page's threads share with the thread. */
	error = wb_mutex_init(&made->lock);
	if (error != 0) {
		free(made->payload);
		free(made);
		return error;
	}

	/* The waker the thread waits on. */
	error = wb_os_waker_open(&made->waker);
	if (error != 0) {
		client_discard(made);
		return error;
	}

	/* The table of the process. */
	error = table_lock();
	if (error != 0) {
		client_discard(made);
		return error;
	}

	/* Refuses one more than the page or the process may have. */
	room = table_room_locked(owner);
	if (!room) {
		table_unlock();
		client_discard(made);
		return EAGAIN;
	}

	/* Listed with its bytes counted as they stand, until the thread trims them. */
	table_add(made, (uint64_t)body->capacity);

	table_unlock();

	/* Takes the body over. */
	made->bytes = body->data;
	made->length = body->length;
	made->have_bytes = 1;

	/* The thread; without it everything is given back. */
	error = wb_thread_start("pdf-client", CLIENT_STACK_BYTES, client_run, made, &made->thread);
	if (error != 0) {
		(void)table_lock();

		table_drop_count(made);
		table_unlink(made);

		table_unlock();
		client_discard(made);
		return error;
	}

	/* The caller's buffer no longer holds the bytes. */
	wb_buffer_init(body);

	/* Succeeded: the thread runs. */
	*client = made;
	return 0;
}

/*
 * Says whether the document is visible.
 */
void
wb_pdf_client_set_visible(
	struct wb_pdf_client *client,
	int visible)
{
	int now;
	int same;
	int error;

	/* Refuses no client. */
	if (client == NULL)
		return;
	now = 0;
	if (visible != 0)
		now = 1;

	/* The thread's view of it. */
	wb_mutex_lock(&client->lock);

	same = 0;
	if (client->visible == now)
		same = 1;
	client->visible = now;

	wb_mutex_unlock(&client->lock);

	/* Nothing changed, so nobody has to look again. */
	if (same)
		return;

	/* The table's view, for choosing which helper to end. */
	error = table_lock();
	if (error == 0) {
		/* The order of hiding, for choosing the longest hidden. */
		if (client->table_visible && !now) {
			client_table.order_sequence++;
			client->table_hidden_at = client_table.order_sequence;
		}

		/*
		 * A visible one is no longer to end for another.  Those waiting
		 * for a place look again, since a place that was coming free may
		 * no longer be.
		 */
		client->table_visible = now;
		if (now)
			client->table_evict = 0;
		table_ring_waiting_locked();

		table_unlock();
	}

	/* The thread looks again. */
	wb_os_waker_ring(client->waker);
}

/*
 * Gives the password for a locked document.
 */
int
wb_pdf_client_password(
	struct wb_pdf_client *client,
	const char *password)
{
	size_t length;

	/* Refuses no client or no password. */
	if (client == NULL || password == NULL)
		return EINVAL;

	/* Refuses one longer than a PDF uses. */
	length = strlen(password);
	if (length > WB_PDF_PASSWORD_MAX)
		return EINVAL;

	/* Left for the thread to take. */
	wb_mutex_lock(&client->lock);

	memset(client->password, 0, sizeof(client->password));
	memcpy(client->password, password, length);
	client->password_given = 1;

	wb_mutex_unlock(&client->lock);

	/* The thread looks again. */
	wb_os_waker_ring(client->waker);

	/* Succeeded: it will be tried. */
	return 0;
}

/*
 * Asks the sizes of pages.
 */
int
wb_pdf_client_ask_sizes(
	struct wb_pdf_client *client,
	uint32_t first,
	uint32_t count)
{
	struct pdf_request *request;

	/* Refuses no client, or a range the protocol cannot carry. */
	if (client == NULL)
		return EINVAL;
	if (count == 0U ||
	    count > PDFP_SIZES_MAX ||
	    first >= PDFP_PAGES_MAX)
		return EINVAL;

	/* The request, which becomes the answer. */
	request = calloc(1, sizeof(*request));
	if (request == NULL)
		return ENOMEM;
	request->kind = PDFP_SIZES;
	request->answer.kind = WB_PDF_ANSWER_SIZES;
	request->answer.first = first;
	request->answer.count = count;

	/* Listed. */
	wb_mutex_lock(&client->lock);

	queue_push(&client->asked, request);

	wb_mutex_unlock(&client->lock);

	/* The thread looks again. */
	wb_os_waker_ring(client->waker);

	/* Succeeded: an answer will come. */
	return 0;
}

/*
 * Asks a tile.
 */
int
wb_pdf_client_ask_tile(
	struct wb_pdf_client *client,
	const struct wb_pdf_tile *tile)
{
	struct pdf_request *request;

	/* Refuses no client or no tile, or one outside the protocol's range (a scale that is not a number fails). */
	if (client == NULL || tile == NULL)
		return EINVAL;
	if (tile->page >= PDFP_PAGES_MAX)
		return EINVAL;
	if (tile->width == 0U || tile->width > PDFP_TILE_WIDTH_MAX)
		return EINVAL;
	if (tile->height == 0U || tile->height > PDFP_TILE_HEIGHT_MAX)
		return EINVAL;
	if (!(tile->scale >= PDFP_SCALE_MIN && tile->scale <= PDFP_SCALE_MAX))
		return EINVAL;

	/* The request, which becomes the answer. */
	request = calloc(1, sizeof(*request));
	if (request == NULL)
		return ENOMEM;
	request->kind = PDFP_TILE;
	request->answer.kind = WB_PDF_ANSWER_TILE;
	request->answer.tile = *tile;

	/* Listed. */
	wb_mutex_lock(&client->lock);

	queue_push(&client->asked, request);

	wb_mutex_unlock(&client->lock);

	/* The thread looks again. */
	wb_os_waker_ring(client->waker);

	/* Succeeded: an answer will come. */
	return 0;
}

/*
 * Asks the links of a page.
 */
int
wb_pdf_client_ask_links(
	struct wb_pdf_client *client,
	uint32_t page)
{
	int error;

	/* Listed as the other questions about a page are. */
	error = client_ask_details(client, PDFP_LINKS, page);
	if (error != 0)
		return error;

	/* Succeeded: an answer will come. */
	return 0;
}

/*
 * Asks the text of a page.
 */
int
wb_pdf_client_ask_text(
	struct wb_pdf_client *client,
	uint32_t page)
{
	int error;

	/* Listed as the other questions about a page are. */
	error = client_ask_details(client, PDFP_TEXT, page);
	if (error != 0)
		return error;

	/* Succeeded: an answer will come. */
	return 0;
}

/*
 * Takes back a tile not sent yet.
 */
int
wb_pdf_client_cancel(
	struct wb_pdf_client *client,
	uint64_t tag)
{
	struct pdf_request *request;
	struct pdf_request *before;

	/* Refuses no client. */
	if (client == NULL)
		return 0;

	/* Unlinks the first asked tile of the tag. */
	wb_mutex_lock(&client->lock);

	before = NULL;
	for (request = client->asked.first; request != NULL; request = request->next) {
		if (request->kind == PDFP_TILE && request->answer.tile.tag == tag)
			break;
		before = request;
	}

	/* Takes it out of the list. */
	if (request != NULL)
		queue_unlink(&client->asked, before, request);

	wb_mutex_unlock(&client->lock);

	/* Nothing of that tag waited. */
	if (request == NULL)
		return 0;

	/* Succeeded: it is gone. */
	free(request);
	return 1;
}

/*
 * Takes the oldest answer: the state first when it changed.
 */
int
wb_pdf_client_take(
	struct wb_pdf_client *client,
	struct wb_pdf_answer *answer)
{
	struct pdf_request *request;

	/* Refuses no client or no place for the answer. */
	if (client == NULL || answer == NULL)
		return 0;
	memset(answer, 0, sizeof(*answer));

	/* A state not told yet comes before the answers. */
	wb_mutex_lock(&client->lock);

	request = NULL;
	if (client->state_changed) {
		*answer = client->state;
		client->state_changed = 0;
	} else {
		request = queue_pop(&client->answers);
	}

	wb_mutex_unlock(&client->lock);

	/* The state was taken. */
	if (answer->kind != 0)
		return 1;

	/* Nothing waits. */
	if (request == NULL)
		return 0;

	/* Succeeded: the answer's arrays go to the caller. */
	*answer = request->answer;
	free(request);
	return 1;
}

/*
 * Frees the arrays of an answer taken.
 */
void
wb_pdf_answer_release(
	struct wb_pdf_answer *answer)
{
	/* Nothing to free. */
	if (answer == NULL)
		return;

	/* The arrays, and then the answer is empty. */
	free(answer->sizes);
	free(answer->pixels);
	free(answer->links);
	free(answer->uris);
	free(answer->characters);
	memset(answer, 0, sizeof(*answer));
}

/*
 * Ends the helper and keeps the bytes (a page put away).
 */
void
wb_pdf_client_suspend(
	struct wb_pdf_client *client)
{
	int error;

	/* Refuses no client. */
	if (client == NULL)
		return;

	/* The thread ends the helper. */
	wb_mutex_lock(&client->lock);

	client->suspended = 1;

	wb_mutex_unlock(&client->lock);

	/* The table may now give up its bytes for other documents. */
	error = table_lock();
	if (error == 0) {
		/* When it was put away: those put away longest give their bytes up first. */
		if (!client->table_suspended) {
			client_table.order_sequence++;
			client->table_suspended_at = client_table.order_sequence;
		}
		client->table_suspended = 1;

		table_unlock();
	}

	/* The thread looks again. */
	wb_os_waker_ring(client->waker);
}

/*
 * Reports whether the document's bytes were given up for other documents.
 */
int
wb_pdf_client_lost(
	struct wb_pdf_client *client)
{
	int error;
	int lost;

	/* No client holds nothing to have lost. */
	if (client == NULL)
		return 0;

	/* What the table decided, which the client's thread may not have carried out yet. */
	lost = 0;
	error = table_lock();
	if (error == 0) {
		lost = client->table_lost;

		table_unlock();
	}

	/* Reports it. */
	return lost;
}

/*
 * Lets the document be shown again.
 */
void
wb_pdf_client_resume(
	struct wb_pdf_client *client)
{
	int error;

	/* Refuses no client. */
	if (client == NULL)
		return;

	/* The table no longer gives its bytes up. */
	error = table_lock();
	if (error == 0) {
		client->table_suspended = 0;

		table_unlock();
	}

	/* The thread may start a helper again. */
	wb_mutex_lock(&client->lock);

	client->suspended = 0;

	wb_mutex_unlock(&client->lock);

	/* The thread looks again. */
	wb_os_waker_ring(client->waker);
}

/*
 * Lets the client go.
 */
void
wb_pdf_client_detach(
	struct wb_pdf_client **client)
{
	struct wb_pdf_client *gone;

	/* Refuses no client (letting go twice is harmless). */
	if (client == NULL || *client == NULL)
		return;
	gone = *client;
	*client = NULL;

	/* Nothing is woken after this returns. */
	wb_mutex_lock(&gone->lock);

	gone->wake = NULL;
	gone->detached = 1;

	wb_mutex_unlock(&gone->lock);

	/* The thread sees it; then this side has made its last access. */
	wb_os_waker_ring(gone->waker);
	portable_atomic_store(&gone->page_left, 1, PORTABLE_RELEASE);
}

/*
 * Joins the threads of clients let go that have ended.
 */
unsigned
wb_pdf_client_collect(
	void)
{
	struct wb_pdf_client *one;
	unsigned left;
	int gone;
	int error;

	/* What can be joined. */
	table_join_finished();

	/* What was let go and is not gone yet: one still held by its page is not counted. */
	error = table_lock();
	if (error != 0)
		return 0;

	left = 0;
	for (one = client_table.clients; one != NULL; one = one->table_next) {
		gone = portable_atomic_load(&one->page_left, PORTABLE_ACQUIRE);
		if (gone)
			left++;
	}
	for (one = client_table.finished; one != NULL; one = one->table_next)
		left++;

	table_unlock();

	/* Reports how many clients let go are still not gone. */
	return left;
}

/*
 * Reports the limits in force.
 */
void
wb_pdf_client_limits(
	struct wb_pdf_limits *limits)
{
	int error;

	/* Refuses no place for them. */
	if (limits == NULL)
		return;
	memset(limits, 0, sizeof(*limits));

	/* The table's, worked out now if not yet. */
	error = table_lock();
	if (error != 0)
		return;

	table_limits_locked();
	*limits = client_table.limits;

	table_unlock();
}

/*
 * Reports whether a helper can be started here at all.
 */
int
wb_pdf_client_available(
	void)
{
	struct wb_pdf_limits limits;
	int children;
	int program;

	/* A system that cannot isolate a child has no helper. */
	children = wb_os_child_available();
	if (!children)
		return 0;

	/* Its program has to be there to be started. */
	wb_pdf_client_limits(&limits);
	if (limits.helper == NULL)
		return 0;
	program = wb_os_child_program(limits.helper);

	/* Reports whether it is. */
	return program;
}

/*
 * Replaces the limits.
 */
void
wb_pdf_client_set_limits(
	const struct wb_pdf_limits *limits)
{
	int error;

	/* Refuses no limits. */
	if (limits == NULL)
		return;

	/* Kept as given. */
	error = table_lock();
	if (error != 0)
		return;

	client_table.limits = *limits;
	client_table.limits_ready = 1;

	table_unlock();
}

/*
 * Reports the counts of the process.
 */
void
wb_pdf_client_statistics(
	struct wb_pdf_statistics *statistics)
{
	struct wb_pdf_client *one;
	int error;

	/* Refuses no place for them. */
	if (statistics == NULL)
		return;
	memset(statistics, 0, sizeof(*statistics));
	statistics->spawns = portable_atomic_load(&client_spawns, PORTABLE_RELAXED);
	statistics->writes = portable_atomic_load(&client_writes, PORTABLE_RELAXED);
	statistics->waits = portable_atomic_load(&client_waits, PORTABLE_RELAXED);

	/* The clients and their helpers. */
	error = table_lock();
	if (error != 0)
		return;

	for (one = client_table.clients; one != NULL; one = one->table_next) {
		statistics->clients++;
		if (one->table_has_child)
			statistics->children++;
	}
	statistics->bytes = client_table.bytes;

	table_unlock();
}

/* Frees a record that never got its thread: the waker when it was made, the mutex and the room. */
static void
client_discard(
	struct wb_pdf_client *client)
{
	/* Closing no waker does nothing. */
	wb_os_waker_close(client->waker);
	wb_mutex_destroy(&client->lock);
	free(client->payload);
	free(client);
}

/* The thread of one client: it lives until the client is let go. */
static void
client_run(
	void *argument)
{
	struct wb_pdf_client *client;
	int going;

	client = argument;

	/* A helper that ended must give EPIPE, not end the browser. */
	(void)wb_os_child_block_sigpipe();

	/* Threads of clients gone before are joined here, so the page's side never waits. */
	table_join_finished();

	/* The bytes trimmed and counted. */
	client_prepare(client);

	/* Until the page's side lets go. */
	going = 1;
	while (going)
		going = client_step(client);

	/* Frees what is held and leaves the record to be joined. */
	client_finish(client);
}

/* Trims the bytes to their length, counts them, and gives up a document that is too large. */
static void
client_prepare(
	struct wb_pdf_client *client)
{
	unsigned char *trimmed;
	int error;
	int over;

	/* The bytes at their length; a failure leaves them as they are. */
	if (client->bytes != NULL && client->length != 0U) {
		trimmed = realloc(client->bytes, client->length);
		if (trimmed != NULL)
			client->bytes = trimmed;
	} else {
		free(client->bytes);
		client->bytes = NULL;
	}

	/* The limits, worked out at the first client. */
	error = table_lock();
	if (error != 0) {
		client_terminal(client, WB_PDF_FAILURE_START);
		return;
	}

	table_limits_locked();
	client->limits = client_table.limits;

	table_unlock();

	/* A document larger than a helper takes. */
	if ((uint64_t)client->length > client->limits.file_max) {
		client_terminal(client, WB_PDF_FAILURE_TOO_LARGE);
		return;
	}

	/* The total, giving up the bytes of documents put away if it must. */
	over = table_account(client, (uint64_t)client->length);
	if (over)
		client_terminal(client, WB_PDF_FAILURE_NO_ROOM);
}

/* One turn of a client's thread; 0 when the client was let go. */
static int
client_step(
	struct wb_pdf_client *client)
{
	int detached;
	int visible;
	int suspended;
	int evict;
	int drop;
	int wanted;
	int waiting;
	int error;

	/* What the page's side asks. */
	wb_mutex_lock(&client->lock);

	detached = client->detached;
	visible = client->visible;
	suspended = client->suspended;
	if (client->password_given) {
		/*
		 * One is taken when the document waits for it, and also while no
		 * helper runs: the last one typed may have gone with a helper
		 * that was ended, and the page still shows its question.
		 */
		if (client->locked || (client->child == NULL && !client->terminal)) {
			memcpy(client->secret, client->password, sizeof(client->secret));
			client->secret_ready = 1;
			client->locked = 0;
		}

		/* The shared copy is wiped either way. */
		client_wipe(client->password, sizeof(client->password));
		client->password_given = 0;
	}

	wb_mutex_unlock(&client->lock);

	/* Let go. */
	if (detached)
		return 0;

	/* A password typed is not kept while the document is put away: it is asked again. */
	if (suspended) {
		client_wipe(client->secret, sizeof(client->secret));
		client->secret_ready = 0;
	}

	/* What the other clients ask. */
	evict = 0;
	drop = 0;
	error = table_lock();
	if (error == 0) {
		evict = client->table_evict;
		drop = client->table_drop_bytes;
		client->table_drop_bytes = 0;

		table_unlock();
	}

	/* Bytes given up for other documents: it has to be loaded again. */
	if (drop && client->have_bytes) {
		client_terminal(client, WB_PDF_FAILURE_LOST);
		evict = 0;
	}

	/* Put away, or asked to make room: the helper ends and the requests wait. */
	if (client->child != NULL) {
		if (suspended ||
		    (evict && !visible))
			client_stop_child(client, 1);
	}

	/* Requests that no helper is needed for. */
	client_settle(client);

	/* A helper, when one is wanted; one still missing waits for a place. */
	waiting = 0;
	if (client->child == NULL) {
		wanted = client_wants_child(client, visible, suspended);
		if (wanted)
			client_start(client);
		if (wanted && client->child == NULL)
			waiting = 1;
	}

	/* What is to be sent. */
	if (client->child != NULL)
		client_send_requests(client);

	/* Waits for something to do, then does it. */
	client_wait(client, waiting);

	/* Goes on. */
	return 1;
}

/* Frees the helper, the bytes and the lists and leaves the record for its joiner. */
static void
client_finish(
	struct wb_pdf_client *client)
{
	struct pdf_queue asked;
	struct pdf_queue answers;
	int error;

	/* The helper; what was in flight goes back to the asked list. */
	if (client->child != NULL)
		client_stop_child(client, 1);

	/* The requests and answers nobody takes, freed outside the mutex. */
	wb_mutex_lock(&client->lock);

	asked = client->asked;
	answers = client->answers;
	memset(&client->asked, 0, sizeof(client->asked));
	memset(&client->answers, 0, sizeof(client->answers));
	client_wipe(client->password, sizeof(client->password));

	wb_mutex_unlock(&client->lock);

	queue_free(&asked);
	queue_free(&answers);

	/* The bytes and the secrets. */
	client_release_bytes(client);
	client_wipe(client->secret, sizeof(client->secret));
	client_wipe(client->out, sizeof(client->out));
	free(client->payload);
	client->payload = NULL;
	free(client->failed_pages);
	client->failed_pages = NULL;

	/* The record joins the finished ones. */
	error = table_lock();
	if (error == 0) {
		table_finished(client);

		table_unlock();
	}
}

/* Answers the requests that need no helper: after a failure for good, and pages known to be none or failed. */
static void
client_settle(
	struct wb_pdf_client *client)
{
	struct pdf_request *request;
	struct pdf_request *next;
	struct pdf_queue kept;
	int answered;
	int settled;

	/* Each asked request, kept or answered. */
	wb_mutex_lock(&client->lock);

	kept.first = NULL;
	kept.last = NULL;
	answered = 0;
	request = client->asked.first;
	while (request != NULL) {
		next = request->next;
		request->next = NULL;

		/* A settled one is answered with nothing; the rest wait. */
		settled = client_request_settled(client, request);
		if (settled) {
			if (request->kind == PDFP_SIZES)
				request->answer.count = 0U;
			queue_push(&client->answers, request);
			answered = 1;
		} else {
			queue_push(&kept, request);
		}

		request = next;
	}
	client->asked = kept;

	/* The page hears of the answers. */
	if (answered && client->wake != NULL)
		client->wake(client->wake_context);

	wb_mutex_unlock(&client->lock);
}

/*
 * Whether a request is answered with nothing and needs no helper (under the
 * client's mutex).  A SIZES that runs past the last page is cut down to it
 * here, so that no request beyond the document is ever sent to a helper.
 */
static int
client_request_settled(
	struct wb_pdf_client *client,
	struct pdf_request *request)
{
	uint32_t page;
	int marked;

	/* After a failure for good nothing is read any more. */
	if (client->terminal)
		return 1;

	/* Before the document opened its pages are not known. */
	if (!client->opened)
		return 0;

	/* Links and text of a page past the last one, or once a helper failed at them. */
	if (request->kind == PDFP_LINKS || request->kind == PDFP_TEXT) {
		if (request->answer.page >= client->page_count || client->details_off)
			return 1;

		/* Those of a page the document has. */
		return 0;
	}

	/* A tile past the last page, or of a page not to be asked again. */
	if (request->kind == PDFP_TILE) {
		page = request->answer.tile.page;
		marked = client_page_failed(client, page);
		if (page >= client->page_count || marked)
			return 1;

		/* A tile of a page the document has. */
		return 0;
	}

	/* Sizes that start past the last page. */
	if (request->answer.first >= client->page_count)
		return 1;

	/* Sizes that run past it, cut to the pages there are. */
	if (request->answer.count > client->page_count - request->answer.first)
		request->answer.count = client->page_count - request->answer.first;

	/* Succeeded: a helper is asked. */
	return 0;
}

/* Whether a helper is to be started now. */
static int
client_wants_child(
	struct wb_pdf_client *client,
	int visible,
	int suspended)
{
	int asked;

	/* Nothing to do it for. */
	if (client->terminal ||
	    client->locked ||
	    !client->have_bytes)
		return 0;
	if (!visible || suspended)
		return 0;

	/* A document not opened yet, one waiting for a helper, or a password to try. */
	if (!client->opened ||
	    client->told_too_many ||
	    client->secret_ready)
		return 1;

	/* An opened document is read again only for a request. */
	wb_mutex_lock(&client->lock);

	asked = 0;
	if (client->asked.first != NULL)
		asked = 1;

	wb_mutex_unlock(&client->lock);

	return asked;
}

/* Lists a question about one page's links or text; 0, EINVAL or ENOMEM. */
static int
client_ask_details(
	struct wb_pdf_client *client,
	uint32_t kind,
	uint32_t page)
{
	struct pdf_request *request;

	/* Refuses no client, or a page the protocol cannot name. */
	if (client == NULL || page >= PDFP_PAGES_MAX)
		return EINVAL;

	/* The request, which becomes the answer. */
	request = calloc(1, sizeof(*request));
	if (request == NULL)
		return ENOMEM;
	request->kind = kind;
	request->answer.kind = WB_PDF_ANSWER_LINKS;
	if (kind == PDFP_TEXT)
		request->answer.kind = WB_PDF_ANSWER_TEXT;
	request->answer.page = page;

	/* Listed. */
	wb_mutex_lock(&client->lock);

	queue_push(&client->asked, request);

	wb_mutex_unlock(&client->lock);

	/* The thread looks again. */
	wb_os_waker_ring(client->waker);

	/* Succeeded: an answer will come. */
	return 0;
}

/* Takes a place among the helpers and starts one. */
static void
client_start(
	struct wb_pdf_client *client)
{
	int error;

	/* A place, or a wait for one. */
	error = table_take_slot(client);
	if (error == EAGAIN)
		return;
	if (error != 0) {
		if (!client->told_too_many) {
			client->told_too_many = 1;
			client_publish(client, WB_PDF_STATE_FAILED, WB_PDF_FAILURE_TOO_MANY, 0);
		}
		return;
	}

	/* The pipes, the slots and the process, with the OPEN to be written. */
	error = client_launch(client);
	if (error != 0) {
		table_release_slot(client);
		client_terminal(client, WB_PDF_FAILURE_START);
		return;
	}

	/* A helper runs: an opened document that waited is shown again. */
	if (client->told_too_many && client->opened)
		client_publish(client, WB_PDF_STATE_OPEN, WB_PDF_FAILURE_NONE, 0);
	client->told_too_many = 0;
}

/* Makes the pipes and the slot file, starts the helper and readies the OPEN; 0 or an errno value. */
static int
client_launch(
	struct wb_pdf_client *client)
{
	struct wb_os_child_plan plan;
	struct wb_os_child_file files[3];
	struct pdfp_message open;
	char number[32];
	char *argv[3];
	int request_child;
	int reply_child;
	size_t password_length;
	int error;

	/* The requests' pipe. */
	error = wb_os_child_pipe(1, &client->request_fd, &request_child);
	if (error != 0)
		return error;

	/* The answers' pipe. */
	error = wb_os_child_pipe(0, &client->reply_fd, &reply_child);
	if (error != 0) {
		wb_os_child_close(request_child);
		wb_os_child_close(client->request_fd);
		client->request_fd = -1;
		return error;
	}

	/* The file of the tiles' pixels, a new one for each helper. */
	error = wb_os_child_shared_file(PDFP_SLOT_FILE_BYTES, &client->slot_fd);
	if (error == 0) {
		/* The helper's descriptors. */
		files[0].from = request_child;
		files[0].to = PDFP_FD_REQUEST;
		files[1].from = reply_child;
		files[1].to = PDFP_FD_REPLY;
		files[2].from = client->slot_fd;
		files[2].to = PDFP_FD_SLOTS;

		/* The program, told who started it. */
		(void)snprintf(number, sizeof(number), "%lu", wb_os_process_id());
		argv[0] = (char *)client->limits.helper;
		argv[1] = number;
		argv[2] = NULL;
		memset(&plan, 0, sizeof(plan));
		plan.path = client->limits.helper;
		plan.argv = argv;
		plan.files = files;
		plan.file_count = 3U;
		plan.memory_max = client->limits.memory_max;
		plan.cpu_seconds = client->limits.cpu_seconds;
		plan.write_max = PDFP_SLOT_FILE_BYTES;
		error = wb_os_child_spawn(&plan, &client->child);
	}

	/* The helper's ends are its own now, or nobody's. */
	wb_os_child_close(request_child);
	wb_os_child_close(reply_child);
	if (error != 0) {
		wb_os_child_close(client->request_fd);
		wb_os_child_close(client->reply_fd);
		wb_os_child_close(client->slot_fd);
		client->request_fd = -1;
		client->reply_fd = -1;
		client->slot_fd = -1;
		return error;
	}

	/* Counted, and made to yield to the browser. */
	(void)portable_atomic_fetch_add(&client_spawns, 1UL, PORTABLE_RELAXED);
	(void)wb_os_child_nice(client->child, CLIENT_NICE);

	/* The OPEN: the header and the password, then the document. */
	password_length = 0U;
	if (client->secret_ready)
		password_length = strlen(client->secret);
	memset(&open, 0, sizeof(open));
	open.kind = PDFP_OPEN;
	client->sequence++;
	open.sequence = client->sequence;
	open.file_length = (uint64_t)client->length;
	open.password_length = (uint32_t)password_length;
	pdfp_encode(&open, client->out);
	memcpy(client->out + PDFP_HEADER_SIZE, client->secret, password_length);
	client->out_length = PDFP_HEADER_SIZE + password_length;
	client->out_done = 0U;
	client->body_done = 0U;
	client->body_pending = 0;
	if (client->length != 0U)
		client->body_pending = 1;
	client->writer_gone = 0;
	client->open_flight = 1;
	client->open_sequence = open.sequence;
	client->sent_password = 0;
	if (password_length != 0U)
		client->sent_password = 1;

	/* The password is not kept past its one try. */
	client_wipe(client->secret, sizeof(client->secret));
	client->secret_ready = 0;

	/* The answers start afresh, and the time runs from here. */
	client->in_done = 0U;
	client->payload_done = 0U;
	client->payload_need = 0U;
	client->waited_ms = 0U;
	client->last_ms = client_now_ms();

	/* Succeeded: the helper runs. */
	return 0;
}

/* Moves requests that may be sent into the flight list and their headers into the output. */
static void
client_send_requests(
	struct wb_pdf_client *client)
{
	struct pdf_request *request;
	struct pdfp_message message;

	/* Nothing is sent before the document opened in this helper, or to one that stopped reading. */
	if (client->open_flight || client->writer_gone)
		return;

	/* What was written is dropped from the front. */
	if (client->out_done != 0U) {
		memmove(client->out, client->out + client->out_done, client->out_length - client->out_done);
		client->out_length -= client->out_done;
		client->out_done = 0U;
	}

	/* One at a time, while the flight list and the output have room. */
	while (client->out_length + PDFP_HEADER_SIZE <= sizeof(client->out)) {
		request = client_next_sendable(client);
		if (request == NULL)
			break;

		/* The header. */
		memset(&message, 0, sizeof(message));
		message.kind = request->kind;
		client->sequence++;
		message.sequence = client->sequence;
		request->sequence = client->sequence;
		switch (request->kind) {
		case PDFP_SIZES:
			message.first = request->answer.first;
			message.count = request->answer.count;
			break;
		case PDFP_TILE:
			message.page = request->answer.tile.page;
			message.scale = request->answer.tile.scale;
			message.x = request->answer.tile.x;
			message.y = request->answer.tile.y;
			message.width = request->answer.tile.width;
			message.height = request->answer.tile.height;
			message.slot = request->slot;
			break;
		default:
			message.page = request->answer.page;
			break;
		}
		pdfp_encode(&message, client->out + client->out_length);
		client->out_length += PDFP_HEADER_SIZE;

		/* The time of the oldest runs from when it was sent. */
		if (client->flight_count == 0U) {
			client->waited_ms = 0U;
			client->last_ms = client_now_ms();
		}
		client->flight[client->flight_count] = request;
		client->flight_count++;
	}
}

/* Takes the first asked request that can be sent now (one SIZES, one LINKS or TEXT, and a TILE for each free slot). */
static struct pdf_request *
client_next_sendable(
	struct wb_pdf_client *client)
{
	struct pdf_request *request;
	struct pdf_request *before;
	unsigned index;
	uint32_t used;
	uint32_t slot;
	int sizes;
	int details;
	int settled;

	/* What is in flight. */
	if (client->flight_count >= CLIENT_FLIGHT_MAX)
		return NULL;
	sizes = 0;
	details = 0;
	used = 0U;
	for (index = 0U; index < client->flight_count; index++) {
		request = client->flight[index];
		switch (request->kind) {
		case PDFP_SIZES:
			sizes = 1;
			break;
		case PDFP_TILE:
			used |= 1U << request->slot;
			break;
		default:
			details = 1;
			break;
		}
	}

	/* The lowest slot not in use, PDFP_SLOTS when every one is. */
	for (slot = 0U; slot < PDFP_SLOTS; slot++) {
		if ((used & (1U << slot)) == 0U)
			break;
	}

	/* The first asked that fits. */
	wb_mutex_lock(&client->lock);

	before = NULL;
	for (request = client->asked.first; request != NULL; request = request->next) {
		/* One that needs no helper stays for the next settling; its asking rang the thread. */
		settled = client_request_settled(client, request);
		if (!settled) {
			if (request->kind == PDFP_SIZES && !sizes)
				break;
			if (request->kind == PDFP_TILE && slot < PDFP_SLOTS)
				break;
			if ((request->kind == PDFP_LINKS || request->kind == PDFP_TEXT) && !details)
				break;
		}
		before = request;
	}

	/* Unlinked, with its slot. */
	if (request != NULL) {
		queue_unlink(&client->asked, before, request);
		request->slot = 0U;
		if (request->kind == PDFP_TILE)
			request->slot = slot;
	}

	wb_mutex_unlock(&client->lock);

	/* The request to send, or none. */
	return request;
}

/*
 * Waits for the helper or a ring, then reads, writes and counts the time.
 * With a helper, or waiting for a place among the helpers, the wait is at
 * most a second; with neither, it lasts until the ring.
 */
static void
client_wait(
	struct wb_pdf_client *client,
	int waiting)
{
	struct wb_os_child_wait_item items[3];
	size_t count;
	size_t reply_item;
	size_t request_item;
	uint32_t limit;
	uint32_t remaining;
	int writing;
	int stuck;
	int timeout;
	int error;

	/* With no helper and no wait for a place, nothing happens before a ring. */
	if (client->child == NULL && !waiting) {
		client_sleep(client);
		return;
	}

	/* The waker first. */
	memset(items, 0, sizeof(items));
	items[0].descriptor = (intptr_t)wb_os_waker_socket(client->waker);
	items[0].wants = WB_OS_CHILD_READABLE;
	count = 1U;
	reply_item = 0U;
	request_item = 0U;
	writing = 0;
	timeout = WB_OS_CHILD_WAIT_MS_MAX;

	/* The helper's ends; its input only while there is something to write. */
	if (client->child != NULL) {
		reply_item = count;
		items[count].descriptor = client->reply_fd;
		items[count].wants = WB_OS_CHILD_READABLE;
		count++;
		if (!client->writer_gone) {
			if (client->out_done < client->out_length || client->body_pending)
				writing = 1;
		}
		if (writing) {
			request_item = count;
			items[count].descriptor = client->request_fd;
			items[count].wants = WB_OS_CHILD_WRITABLE;
			count++;
		}

		/* Not past the time the oldest request has left. */
		if (client->open_flight || client->flight_count != 0U) {
			limit = client->limits.request_ms;
			if (client->open_flight)
				limit = client->limits.open_ms;
			remaining = 0U;
			if (limit > client->waited_ms)
				remaining = limit - client->waited_ms;
			if (remaining < (uint32_t)timeout)
				timeout = (int)remaining;
		}
	}

	/* The wait. */
	(void)portable_atomic_fetch_add(&client_waits, 1UL, PORTABLE_RELAXED);
	error = wb_os_child_wait(items, count, timeout);

	/* A failed wait found nothing; the time is still counted. */
	if (error != 0)
		memset(items, 0, sizeof(items));

	/* A ring is taken off; the next turn looks at what was asked. */
	if (items[0].found != 0U)
		wb_os_waker_drain(client->waker);

	/* Writes what the helper's input takes. */
	if (client->child != NULL &&
	    writing &&
	    items[request_item].found != 0U)
		client_write(client);

	/* Reads the answers there are. */
	if (client->child != NULL &&
	    reply_item != 0U &&
	    items[reply_item].found != 0U)
		client_read(client);

	/*
	 * A helper that owes nothing but cannot be written to, having answered
	 * without reading or stopped reading, would never be asked again.
	 */
	stuck = 0;
	if (client->child != NULL &&
	    !client->open_flight &&
	    client->flight_count == 0U) {
		if (client->writer_gone)
			stuck = 1;
		else if (client->out_done < client->out_length)
			stuck = 1;
	}

	/* It is ended as one that failed. */
	if (stuck)
		client_child_ended(client, 1);

	/* The time the oldest request has had. */
	if (client->child != NULL)
		client_tick(client);
}

/* Waits for a ring for as long as it takes, then takes it off. */
static void
client_sleep(
	struct wb_pdf_client *client)
{
	struct wb_os_poll_item item;
	size_t ready;
	int error;

	/* The waker alone. */
	memset(&item, 0, sizeof(item));
	item.socket = wb_os_waker_socket(client->waker);
	item.wants = WB_OS_POLL_READABLE;

	/* The wait, without end. */
	(void)portable_atomic_fetch_add(&client_waits, 1UL, PORTABLE_RELAXED);
	ready = 0U;
	error = wb_os_poll(&item, 1U, -1, &ready);

	/* A wait the system refused is not tried again at once. */
	if (error != 0) {
		(void)wb_os_child_wait(NULL, 0U, WB_OS_CHILD_WAIT_MS_MAX);
		return;
	}

	/* The ring is taken off; the next turn looks at what was asked. */
	if (item.found != 0U)
		wb_os_waker_drain(client->waker);
}

/* Writes one piece of the output: the headers first, then the document's bytes. */
static void
client_write(
	struct wb_pdf_client *client)
{
	const unsigned char *from;
	size_t length;
	size_t written;
	int body;
	int error;

	/* What comes next. */
	body = 0;
	if (client->out_done < client->out_length) {
		from = client->out + client->out_done;
		length = client->out_length - client->out_done;
	} else if (client->body_pending) {
		body = 1;
		from = client->bytes + client->body_done;
		length = client->length - client->body_done;
		if (length > CLIENT_WRITE_CHUNK)
			length = CLIENT_WRITE_CHUNK;
	} else {
		return;
	}

	/* One write. */
	(void)portable_atomic_fetch_add(&client_writes, 1UL, PORTABLE_RELAXED);
	error = wb_os_child_write(client->request_fd, from, length, &written);
	if (error == EAGAIN)
		return;

	/* The helper stopped reading: its answers say what it made of it. */
	if (error == EPIPE) {
		client->writer_gone = 1;
		client->body_pending = 0;
		client_wipe(client->out, sizeof(client->out));
		client->out_length = 0U;
		client->out_done = 0U;
		return;
	}

	/* A pipe that fails otherwise ends the helper. */
	if (error != 0) {
		client_child_ended(client, 1);
		return;
	}

	/* The piece counted. */
	if (body) {
		client->body_done += written;
		if (client->body_done >= client->length)
			client->body_pending = 0;
		return;
	}
	client->out_done += written;

	/* The headers, password among them, are wiped once written. */
	if (client->out_done == client->out_length) {
		client_wipe(client->out, sizeof(client->out));
		client->out_length = 0U;
		client->out_done = 0U;
	}
}

/* Reads answers and takes them one by one. */
static void
client_read(
	struct wb_pdf_client *client)
{
	size_t count;
	size_t messages;
	unsigned char *grown;
	int complete;
	int error;
	int decoded;

	/* A few answers in one turn, so what the page asks is seen between them. */
	messages = 0U;
	while (messages < CLIENT_READ_MESSAGES && client->child != NULL) {
		/* The header, then the payload its kind has. */
		complete = 0;
		if (client->in_done < PDFP_HEADER_SIZE) {
			error = wb_os_child_read(client->reply_fd, client->in_header + client->in_done, PDFP_HEADER_SIZE - client->in_done, &count);
		} else {
			error = wb_os_child_read(client->reply_fd, client->payload + client->payload_done, client->payload_need - client->payload_done, &count);
		}

		/* Nothing more now. */
		if (error == EAGAIN)
			return;

		/* The helper closed its end, or the pipe failed. */
		if (error != 0 || count == 0U) {
			client_child_ended(client, 0);
			return;
		}

		/* Bytes nobody asked for. */
		if (!client->open_flight && client->flight_count == 0U) {
			client_child_ended(client, 1);
			return;
		}

		/* A header completed: it must be an answer of the protocol. */
		if (client->in_done < PDFP_HEADER_SIZE) {
			client->in_done += count;
			if (client->in_done < PDFP_HEADER_SIZE)
				continue;
			decoded = pdfp_decode_reply(client->in_header, &client->reply);
			if (decoded != 0 || client->reply.payload_length > PDFP_REPLY_PAYLOAD_MAX) {
				client_child_ended(client, 1);
				return;
			}

			/* More room for a longer answer; a helper is ended when there is none. */
			if (client->reply.payload_length > client->payload_room) {
				grown = realloc(client->payload, client->reply.payload_length);
				if (grown == NULL) {
					client_child_ended(client, 1);
					return;
				}
				client->payload = grown;
				client->payload_room = client->reply.payload_length;
			}
			client->payload_need = client->reply.payload_length;
			client->payload_done = 0U;
		} else {
			client->payload_done += count;
		}

		/* The whole message is in. */
		if (client->payload_done >= client->payload_need)
			complete = 1;
		if (!complete)
			continue;
		client->in_done = 0U;
		client->payload_done = 0U;
		client->payload_need = 0U;
		messages++;
		error = client_message(client);
		if (error != 0) {
			client_child_ended(client, 1);
			return;
		}
	}
}

/* Takes one whole answer; 0, or -1 for one the helper must be ended for. */
static int
client_message(
	struct wb_pdf_client *client)
{
	struct pdf_request *request;
	struct pdfp_message asked;
	int matches;
	int error;

	/* The OPEN's answer. */
	if (client->open_flight) {
		error = client_opened_message(client);
		return error;
	}

	/* The oldest request sent, as it was sent. */
	if (client->flight_count == 0U)
		return -1;
	request = client->flight[0];
	memset(&asked, 0, sizeof(asked));
	asked.kind = request->kind;
	asked.sequence = request->sequence;
	switch (request->kind) {
	case PDFP_SIZES:
		asked.first = request->answer.first;
		asked.count = request->answer.count;
		break;
	case PDFP_TILE:
		asked.page = request->answer.tile.page;
		asked.slot = request->slot;
		break;
	default:
		asked.page = request->answer.page;
		break;
	}

	/* The answer is for it, or for nothing. */
	matches = pdfp_reply_matches(&asked, &client->reply, client->pages_total);
	if (!matches)
		return -1;

	/* The kind's own work. */
	switch (request->kind) {
	case PDFP_SIZES:
		error = client_sizes_message(client, request);
		break;
	case PDFP_TILE:
		error = client_tile_message(client, request);
		break;
	case PDFP_LINKS:
		error = client_links_message(client, request);
		break;
	default:
		error = client_text_message(client, request);
		break;
	}

	/* Reports an answer the helper must be ended for. */
	if (error != 0)
		return -1;

	/* Succeeded: the answer is taken. */
	return 0;
}

/* Takes the OPENED; 0, or -1 for a helper to be ended. */
static int
client_opened_message(
	struct wb_pdf_client *client)
{
	struct pdfp_message asked;
	uint32_t shown;
	int matches;
	int password_wrong;
	int error;

	/* It answers the OPEN. */
	memset(&asked, 0, sizeof(asked));
	asked.kind = PDFP_OPEN;
	asked.sequence = client->open_sequence;
	matches = pdfp_reply_matches(&asked, &client->reply, 0U);
	if (!matches)
		return -1;

	/* A document cannot open before all its bytes were written. */
	if (client->reply.status == PDFP_OK &&
	    (client->body_pending ||
	     client->writer_gone ||
	     client->out_length != 0U))
		return -1;
	client->open_flight = 0;
	client->waited_ms = 0U;

	/* A password is needed, or the one given is wrong: the helper is not kept while the person types. */
	if (client->reply.status == PDFP_PASSWORD) {
		password_wrong = client->sent_password;
		client->locked = 1;
		client_stop_child(client, 0);
		error = table_lock();
		if (error == 0) {
			client->table_has_password = 1;

			table_unlock();
		}
		client_publish(client, WB_PDF_STATE_LOCKED, WB_PDF_FAILURE_NONE, password_wrong);
		return 0;
	}

	/* The other failures are the same every time. */
	if (client->reply.status == PDFP_FORMAT) {
		client_terminal(client, WB_PDF_FAILURE_FORMAT);
		return 0;
	}
	if (client->reply.status == PDFP_NOMEM) {
		client_terminal(client, WB_PDF_FAILURE_TOO_LARGE);
		return 0;
	}
	if (client->reply.status != PDFP_OK) {
		client_terminal(client, WB_PDF_FAILURE_UNSUPPORTED);
		return 0;
	}

	/* A document of no page shows nothing. */
	if (client->reply.page_count == 0U) {
		client_terminal(client, WB_PDF_FAILURE_EMPTY);
		return 0;
	}
	client->pages_total = client->reply.page_count;

	/* The first time: the pages shown, and a mark for each that must not be asked again. */
	if (!client->opened) {
		shown = client->reply.page_count;
		if (shown > WB_PDF_PAGES_SHOWN_MAX)
			shown = WB_PDF_PAGES_SHOWN_MAX;
		client->failed_pages = calloc(((size_t)shown + 7U) / 8U, 1U);
		if (client->failed_pages == NULL) {
			client_terminal(client, WB_PDF_FAILURE_TOO_LARGE);
			return 0;
		}
		client->page_count = shown;
		client->opened = 1;
	}

	/* Told to the page. */
	client_publish(client, WB_PDF_STATE_OPEN, WB_PDF_FAILURE_NONE, 0);
	return 0;
}

/* Takes the sizes of a SIZES; 0. */
static int
client_sizes_message(
	struct wb_pdf_client *client,
	struct pdf_request *request)
{
	const unsigned char *entry;
	float *sizes;
	float width;
	float height;
	uint32_t index;
	uint32_t count;
	int valid;

	/* Room for the sizes; without it the answer is empty. */
	count = request->answer.count;
	sizes = malloc((size_t)count * 2U * sizeof(*sizes));
	if (sizes == NULL)
		count = 0U;

	/* Each page's size; one that cannot be used is placed as a letter page and never drawn. */
	for (index = 0U; index < count; index++) {
		entry = client->payload + (size_t)index * PDFP_SIZES_ENTRY;
		pdfp_size_decode(entry, &width, &height);
		valid = pdfp_page_size_valid(width, height);
		if (!valid) {
			width = 612.0f;
			height = 792.0f;
			client_fail_page(client, request->answer.first + index);
		}
		sizes[index * 2U] = width;
		sizes[index * 2U + 1U] = height;
	}

	/* Answered. */
	request->answer.sizes = sizes;
	request->answer.count = count;
	client_flight_remove(client, 0U);
	client->waited_ms = 0U;
	client_answer(client, request);
	return 0;
}

/*
 * Takes the links of a LINKS; 0, or -1 for a helper to be ended.  Every
 * entry and every byte of a URI is checked before any is taken, and the URIs
 * have to follow one another, so that together they are no longer than the
 * helper said.
 */
static int
client_links_message(
	struct wb_pdf_client *client,
	struct pdf_request *request)
{
	const unsigned char *uris;
	struct pdfp_link entry;
	struct wb_pdf_link *links;
	struct wb_pdf_link *link;
	char *copies;
	uint32_t count;
	uint32_t uris_length;
	uint32_t index;
	uint32_t at;
	uint32_t used;
	size_t filled;
	int valid;

	/* A page the helper could not read is answered so, and the helper goes on. */
	count = client->reply.count;
	uris_length = client->reply.uris_length;
	if (client->reply.status != PDFP_OK) {
		client_flight_remove(client, 0U);
		client->waited_ms = 0U;
		client_answer(client, request);
		return 0;
	}

	/* Each entry, its URI after the one before it and made of printable ASCII only. */
	uris = client->payload + (size_t)count * PDFP_LINK_ENTRY;
	used = 0U;
	for (index = 0U; index < count; index++) {
		pdfp_link_decode(client->payload + (size_t)index * PDFP_LINK_ENTRY, &entry);
		valid = pdfp_link_valid(&entry, uris_length, client->pages_total);
		if (!valid)
			return -1;
		if (entry.kind != PDFP_LINK_URI)
			continue;
		if (entry.value != used)
			return -1;
		for (at = 0U; at < entry.length; at++) {
			if (uris[used + at] < 0x21U || uris[used + at] > 0x7eU)
				return -1;
		}
		used += entry.length;
	}

	/* Room for the links and the URIs, each with its NUL; without it the page is not read. */
	links = NULL;
	copies = NULL;
	if (count != 0U) {
		links = calloc(count, sizeof(*links));
		copies = malloc((size_t)uris_length + (size_t)count);
		if (links == NULL || copies == NULL) {
			free(links);
			free(copies);
			client_flight_remove(client, 0U);
			client->waited_ms = 0U;
			client_answer(client, request);
			return 0;
		}
	}

	/* The links as the page's side sees them. */
	filled = 0U;
	for (index = 0U; index < count; index++) {
		pdfp_link_decode(client->payload + (size_t)index * PDFP_LINK_ENTRY, &entry);
		link = &links[index];
		link->left = entry.left;
		link->top = entry.top;
		link->right = entry.right;
		link->bottom = entry.bottom;
		if (entry.kind == PDFP_LINK_PAGE) {
			link->page = entry.value;
			link->page_top = entry.page_top;
			continue;
		}

		/* The URI's own copy, ended. */
		memcpy(copies + filled, uris + entry.value, entry.length);
		copies[filled + entry.length] = '\0';
		link->uri = copies + filled;
		filled += (size_t)entry.length + 1U;
	}

	/* Answered. */
	request->answer.count = count;
	request->answer.read = 1;
	request->answer.links = links;
	request->answer.uris = copies;
	client_flight_remove(client, 0U);
	client->waited_ms = 0U;
	client_answer(client, request);
	return 0;
}

/* Takes the characters of a TEXT; 0, or -1 for a helper to be ended. */
static int
client_text_message(
	struct wb_pdf_client *client,
	struct pdf_request *request)
{
	struct pdfp_character entry;
	struct wb_pdf_character *characters;
	struct wb_pdf_character *character;
	uint32_t count;
	uint32_t index;
	int valid;

	/* A page the helper could not read is answered so, and the helper goes on. */
	count = client->reply.count;
	if (client->reply.status != PDFP_OK) {
		client_flight_remove(client, 0U);
		client->waited_ms = 0U;
		client_answer(client, request);
		return 0;
	}

	/* Every entry is checked before any is taken. */
	for (index = 0U; index < count; index++) {
		pdfp_character_decode(client->payload + (size_t)index * PDFP_CHARACTER_ENTRY, &entry);
		valid = pdfp_character_valid(&entry);
		if (!valid)
			return -1;
	}

	/* Room for the characters; without it the page is not read. */
	characters = NULL;
	if (count != 0U) {
		characters = calloc(count, sizeof(*characters));
		if (characters == NULL) {
			client_flight_remove(client, 0U);
			client->waited_ms = 0U;
			client_answer(client, request);
			return 0;
		}
	}

	/* The characters as the page's side sees them. */
	for (index = 0U; index < count; index++) {
		pdfp_character_decode(client->payload + (size_t)index * PDFP_CHARACTER_ENTRY, &entry);
		character = &characters[index];
		character->character = entry.character;
		character->line_end = (int)entry.line_end;
		character->left = entry.left;
		character->top = entry.top;
		character->right = entry.right;
		character->bottom = entry.bottom;
	}

	/* Answered. */
	request->answer.count = count;
	request->answer.read = 1;
	request->answer.characters = characters;
	client_flight_remove(client, 0U);
	client->waited_ms = 0U;
	client_answer(client, request);
	return 0;
}

/* Takes a tile, copying its pixels out of the slot; 0, or -1 for a helper to be ended. */
static int
client_tile_message(
	struct wb_pdf_client *client,
	struct pdf_request *request)
{
	uint32_t *pixels;
	size_t count;
	size_t index;
	uint64_t offset;
	int error;

	/* Only a slot's pixels may be read; a status the protocol has no use for here is a bad helper. */
	if (client->reply.status == PDFP_PASSWORD)
		return -1;

	/* A helper out of memory is replaced once; a second time the page is not drawn. */
	if (client->reply.status == PDFP_NOMEM && !request->retried) {
		request->retried = 1;
		client_stop_child(client, 1);
		return 0;
	}

	/* A page that cannot be drawn is not asked again. */
	if (client->reply.status != PDFP_OK) {
		client_fail_page(client, request->answer.tile.page);
		client_flight_remove(client, 0U);
		client->waited_ms = 0U;
		client_answer(client, request);
		return 0;
	}

	/* The pixels, of the size asked, read before the slot is used again. */
	request->answer.blank = (int)client->reply.blank;
	request->answer.flags = client->reply.flags;
	request->answer.drawn = 1;
	if (!request->answer.blank) {
		count = (size_t)request->answer.tile.width * (size_t)request->answer.tile.height;
		pixels = malloc(count * sizeof(*pixels));
		if (pixels == NULL) {
			request->answer.drawn = 0;
		} else {
			offset = (uint64_t)request->slot * (uint64_t)PDFP_SLOT_BYTES;
			error = wb_os_child_read_at(client->slot_fd, pixels, count * sizeof(*pixels), offset);
			if (error != 0) {
				free(pixels);
				return -1;
			}

			/* The helper's alpha is not taken. */
			for (index = 0U; index < count; index++)
				pixels[index] |= 0xff000000U;
			request->answer.pixels = pixels;
		}
	}

	/* Answered. */
	client_flight_remove(client, 0U);
	client->waited_ms = 0U;
	client_answer(client, request);
	return 0;
}

/* Counts the time the oldest request has had and ends a helper past its limit. */
static void
client_tick(
	struct wb_pdf_client *client)
{
	uint64_t now;
	uint64_t step;
	uint32_t limit;

	/* The time since the last look; a long step is a sleep of the machine. */
	now = client_now_ms();
	step = now - client->last_ms;
	client->last_ms = now;
	if (step >= CLIENT_SLEEP_MS)
		return;

	/* Nothing waits. */
	if (!client->open_flight && client->flight_count == 0U)
		return;
	client->waited_ms += (uint32_t)step;

	/* The limit of the oldest. */
	limit = client->limits.request_ms;
	if (client->open_flight)
		limit = client->limits.open_ms;
	if (client->waited_ms >= limit)
		client_child_ended(client, 1);
}

/*
 * The helper is over: it closed its end (ours 0), or it misbehaved or was
 * too slow and is ended here (ours 1).  Collects it and decides what comes
 * next.
 */
static void
client_child_ended(
	struct wb_pdf_client *client,
	int ours)
{
	struct wb_os_child_end end;
	struct pdf_request *head;
	uint64_t cpu_line;
	uint64_t cpu_limit;
	int killed;
	int was_open;
	int stopped_reading;
	int exhausted;

	/* Collects it, and lets its place go. */
	was_open = client->open_flight;
	stopped_reading = client->writer_gone;
	memset(&end, 0, sizeof(end));
	killed = client_collect_child(client, ours, &end);

	/* The processor time it was given, used up, is no failure. */
	cpu_limit = client->limits.cpu_seconds;
	if (cpu_limit < 4U)
		cpu_line = cpu_limit * 500U;
	else
		cpu_line = (cpu_limit - 2U) * 1000U;
	exhausted = 0;
	if (!ours &&
	    !killed &&
	    end.signalled &&
	    end.cpu_ms >= cpu_line)
		exhausted = 1;
	if (exhausted) {
		client_requeue(client);
		return;
	}

	/*
	 * A helper that failed reading links or text costs only those: they are
	 * not asked again, and the failure is not held against the pages.
	 */
	head = NULL;
	if (client->flight_count != 0U)
		head = client->flight[0];
	if (head != NULL && (head->kind == PDFP_LINKS || head->kind == PDFP_TEXT)) {
		client->details_off = 1;
		client_flight_remove(client, 0U);
		client_answer(client, head);
		client_requeue(client);
		return;
	}

	/* The statuses that say it could not start. */
	if (!ours &&
	    !killed &&
	    !end.signalled) {
		if (end.code == PDFP_EXIT_USAGE ||
		    end.code == PDFP_EXIT_NO_SANDBOX ||
		    end.code == PDFP_EXIT_BAD_REQUEST ||
		    end.code == 127) {
			client_terminal(client, WB_PDF_FAILURE_START);
			return;
		}
	}

	/* A helper that stopped reading the document and gave no answer never started. */
	if (!ours &&
	    was_open &&
	    stopped_reading) {
		client_terminal(client, WB_PDF_FAILURE_START);
		return;
	}

	/* An OPEN or a SIZES fails the same way every time. */
	if (was_open ||
	    (head != NULL && head->kind == PDFP_SIZES)) {
		client_terminal(client, WB_PDF_FAILURE_CRASHED);
		return;
	}

	/* A document that fails too often is given up. */
	if (client->restarts >= CLIENT_RESTARTS) {
		client_terminal(client, WB_PDF_FAILURE_CRASHED);
		return;
	}
	client->restarts++;

	/* The page being drawn is left out; the rest are sent again. */
	if (head != NULL) {
		client_fail_page(client, head->answer.tile.page);
		client_flight_remove(client, 0U);
		client_answer(client, head);
	}
	client_requeue(client);
}

/* Ends the helper by the client's own choice and puts its requests back. */
static void
client_stop_child(
	struct wb_pdf_client *client,
	int kill_first)
{
	struct wb_os_child_end end;

	/* Ends and collects it. */
	memset(&end, 0, sizeof(end));
	(void)client_collect_child(client, kill_first, &end);

	/* What it was to answer waits again. */
	client_requeue(client);
}

/*
 * Collects the helper, closes its descriptors and gives its place back.
 * Returns 1 when it had to be killed.  A helper that was asked to end by
 * itself is given a moment first.
 */
static int
client_collect_child(
	struct wb_pdf_client *client,
	int kill_first,
	struct wb_os_child_end *end)
{
	struct wb_os_child *child;
	int killed;
	int wait;
	int error;

	child = client->child;
	client->child = NULL;
	killed = 0;

	/* Its input closed, a helper that reads ends by itself. */
	wb_os_child_close(client->request_fd);
	client->request_fd = -1;
	if (kill_first) {
		(void)wb_os_child_kill(child);
		killed = 1;
	} else {
		/* A moment to end by itself. */
		for (wait = 0; wait < CLIENT_REAP_WAITS; wait++) {
			error = wb_os_child_reap(child, 0, end);
			if (error != EAGAIN)
				break;
			(void)wb_os_child_wait(NULL, 0U, CLIENT_REAP_WAIT_MS);
		}

		/* Still running: ended here. */
		if (wait == CLIENT_REAP_WAITS) {
			(void)wb_os_child_kill(child);
			killed = 1;
		}
	}

	/* The record goes with the collection. */
	if (killed)
		(void)wb_os_child_reap(child, 1, end);

	/* The other descriptors, and the place. */
	wb_os_child_close(client->reply_fd);
	wb_os_child_close(client->slot_fd);
	client->reply_fd = -1;
	client->slot_fd = -1;
	table_release_slot(client);

	/* The conversation with it is over. */
	client_wipe(client->out, sizeof(client->out));
	client->out_length = 0U;
	client->out_done = 0U;
	client->body_pending = 0;
	client->writer_gone = 0;
	client->open_flight = 0;
	client->in_done = 0U;
	client->payload_done = 0U;
	client->payload_need = 0U;
	client->waited_ms = 0U;

	/* Reports whether it was killed here. */
	return killed;
}

/* Puts the requests sent and not answered back at the front of the asked list, in their order. */
static void
client_requeue(
	struct wb_pdf_client *client)
{
	unsigned index;

	/* From the last to the first, so the first ends up at the front. */
	wb_mutex_lock(&client->lock);

	for (index = client->flight_count; index != 0U; index--)
		queue_push_front(&client->asked, client->flight[index - 1U]);

	wb_mutex_unlock(&client->lock);

	client->flight_count = 0U;
}

/* Takes one entry out of the flight list. */
static void
client_flight_remove(
	struct wb_pdf_client *client,
	unsigned index)
{
	unsigned at;

	/* The later ones move up. */
	for (at = index + 1U; at < client->flight_count; at++)
		client->flight[at - 1U] = client->flight[at];
	client->flight_count--;
}

/* Gives a document up for good: the helper ends, the bytes go, the requests are answered with nothing. */
static void
client_terminal(
	struct wb_pdf_client *client,
	int failure)
{
	struct pdf_request *request;

	client->terminal = 1;

	/* The helper. */
	if (client->child != NULL)
		client_stop_child(client, 1);

	/* What was in flight is answered with nothing. */
	while (client->flight_count != 0U) {
		request = client->flight[0];
		client_flight_remove(client, 0U);
		if (request->kind == PDFP_SIZES)
			request->answer.count = 0U;
		client_answer(client, request);
	}

	/* The bytes and the password. */
	client_release_bytes(client);
	client_wipe(client->secret, sizeof(client->secret));
	client->secret_ready = 0;
	client_publish(client, WB_PDF_STATE_FAILED, failure, 0);

	/* The asked ones are answered at once. */
	client_settle(client);
}

/* Frees the document's bytes and takes them off the total. */
static void
client_release_bytes(
	struct wb_pdf_client *client)
{
	int error;

	/* The bytes. */
	free(client->bytes);
	client->bytes = NULL;
	client->length = 0U;
	client->have_bytes = 0;

	/* The total. */
	error = table_lock();
	if (error == 0) {
		table_drop_count(client);

		table_unlock();
	}
}

/* Says a state to the page (the latest wins until it is taken). */
static void
client_publish(
	struct wb_pdf_client *client,
	int state,
	int failure,
	int password_wrong)
{
	wb_mutex_lock(&client->lock);

	memset(&client->state, 0, sizeof(client->state));
	client->state.kind = WB_PDF_ANSWER_STATE;
	client->state.state = state;
	client->state.failure = failure;
	client->state.page_count = client->page_count;
	client->state.pages_total = client->pages_total;
	client->state.password_wrong = password_wrong;
	client->state_changed = 1;
	if (client->wake != NULL)
		client->wake(client->wake_context);

	wb_mutex_unlock(&client->lock);
}

/* Lists an answer and wakes the page. */
static void
client_answer(
	struct wb_pdf_client *client,
	struct pdf_request *request)
{
	wb_mutex_lock(&client->lock);

	queue_push(&client->answers, request);
	if (client->wake != NULL)
		client->wake(client->wake_context);

	wb_mutex_unlock(&client->lock);
}

/* Marks a page not to be asked again. */
static void
client_fail_page(
	struct wb_pdf_client *client,
	uint32_t page)
{
	/* Only a page shown has a mark. */
	if (client->failed_pages == NULL || page >= client->page_count)
		return;
	client->failed_pages[page / 8U] |= (unsigned char)(1U << (page % 8U));
}

/* Whether a page was marked. */
static int
client_page_failed(
	const struct wb_pdf_client *client,
	uint32_t page)
{
	/* Only a page shown has a mark. */
	if (client->failed_pages == NULL || page >= client->page_count)
		return 0;
	if ((client->failed_pages[page / 8U] & (1U << (page % 8U))) == 0U)
		return 0;
	return 1;
}

/* Fills a buffer with zeros in a way the compiler may not leave out. */
static void
client_wipe(
	void *bytes,
	size_t length)
{
	volatile unsigned char *at;
	size_t index;

	/* One byte at a time, through a pointer that says each write matters. */
	at = bytes;
	for (index = 0U; index < length; index++)
		at[index] = 0U;
}

/* The monotonic time in milliseconds. */
static uint64_t
client_now_ms(
	void)
{
	uint64_t nanoseconds;

	/* The clock. */
	nanoseconds = wb_os_monotonic_ns();
	return nanoseconds / 1000000U;
}

/* Puts a request at the end of a list. */
static void
queue_push(
	struct pdf_queue *queue,
	struct pdf_request *request)
{
	/* The last link. */
	request->next = NULL;
	if (queue->last == NULL)
		queue->first = request;
	else
		queue->last->next = request;
	queue->last = request;
}

/* Puts a request at the front of a list. */
static void
queue_push_front(
	struct pdf_queue *queue,
	struct pdf_request *request)
{
	/* The first link. */
	request->next = queue->first;
	queue->first = request;
	if (queue->last == NULL)
		queue->last = request;
}

/* Takes the first request of a list, or NULL. */
static struct pdf_request *
queue_pop(
	struct pdf_queue *queue)
{
	struct pdf_request *request;

	/* The first, unlinked. */
	request = queue->first;
	if (request == NULL)
		return NULL;
	queue->first = request->next;
	if (queue->first == NULL)
		queue->last = NULL;
	request->next = NULL;
	return request;
}

/* Takes a request out of a list; before is the one ahead of it, NULL at the front. */
static void
queue_unlink(
	struct pdf_queue *queue,
	struct pdf_request *before,
	struct pdf_request *request)
{
	/* The link that named it, and the end of the list. */
	if (before == NULL)
		queue->first = request->next;
	else
		before->next = request->next;
	if (queue->last == request)
		queue->last = before;
	request->next = NULL;
}

/* Frees a list of requests and what their answers hold. */
static void
queue_free(
	struct pdf_queue *queue)
{
	struct pdf_request *request;

	/* One at a time. */
	for (;;) {
		request = queue_pop(queue);
		if (request == NULL)
			break;
		wb_pdf_answer_release(&request->answer);
		free(request);
	}
}

/* Takes the table's mutex; 0 or what making it reported. */
static int
table_lock(
	void)
{
	int error;

	/* The static mutex, made at the first use. */
	error = wb_static_mutex_lock(&client_table_lock);
	if (error != 0)
		return error;

	/* Succeeded: the table is held. */
	return 0;
}

/* Gives the table's mutex back. */
static void
table_unlock(
	void)
{
	wb_static_mutex_unlock(&client_table_lock);
}

/* Works out the limits from the machine's memory, once (the table's mutex held). */
static void
table_limits_locked(
	void)
{
	uint64_t physical;
	uint64_t memory;
	uint64_t bytes;
	uint64_t fit;
	unsigned children;
	struct wb_pdf_limits *limits;
	int error;

	/* Set already, by the machine or by a test. */
	if (client_table.limits_ready)
		return;

	/* The machine's memory, or a small one when it does not say. */
	error = wb_os_physical_memory(&physical);
	if (error != 0 || physical == 0U)
		physical = CLIENT_PHYSICAL_GUESS;

	/* One helper: an eighth of the memory, between the two limits. */
	memory = physical / 8U;
	if (memory < CLIENT_MEMORY_MIN)
		memory = CLIENT_MEMORY_MIN;
	if (memory > CLIENT_MEMORY_MAX)
		memory = CLIENT_MEMORY_MAX;

	/* The helpers together: a quarter of the memory, at least one, at most four. */
	fit = (physical / 4U) / memory;
	children = CLIENT_CHILDREN_MAX;
	if (fit < (uint64_t)CLIENT_CHILDREN_MAX)
		children = (unsigned)fit;
	if (children == 0U)
		children = 1U;

	/* The documents' bytes: an eighth, at most half a gibibyte. */
	bytes = physical / 8U;
	if (bytes > CLIENT_BYTES_MAX)
		bytes = CLIENT_BYTES_MAX;

	/* Kept. */
	limits = &client_table.limits;
	limits->helper = WB_PDF_HELPER;
	limits->memory_max = memory;
	limits->cpu_seconds = CLIENT_CPU_SECONDS;
	limits->file_max = PDFP_FILE_MAX;
	if (memory / 3U < limits->file_max)
		limits->file_max = memory / 3U;
	limits->bytes_max = bytes;
	limits->children_max = children;
	limits->page_children_max = CLIENT_PAGE_CHILDREN;
	limits->open_ms = CLIENT_OPEN_MS;
	limits->request_ms = CLIENT_REQUEST_MS;
	client_table.limits_ready = 1;
}

/* Whether one more client may be made for a page (the table's mutex held). */
static int
table_room_locked(
	const void *owner)
{
	struct wb_pdf_client *one;
	unsigned total;
	unsigned of_page;
	int gone;

	/* One its page let go counts for the process until its thread ends, but no longer for the page. */
	total = 0U;
	of_page = 0U;
	for (one = client_table.clients; one != NULL; one = one->table_next) {
		total++;
		gone = portable_atomic_load(&one->page_left, PORTABLE_ACQUIRE);
		if (!gone && one->owner == owner)
			of_page++;
	}

	/* The process's limit, and the page's. */
	if (total >= CLIENT_COUNT_MAX)
		return 0;
	if (of_page >= CLIENT_PAGE_COUNT_MAX)
		return 0;

	/* Succeeded: there is room for one. */
	return 1;
}

/* Lists a new client with its bytes counted (the table's mutex held). */
static void
table_add(
	struct wb_pdf_client *client,
	uint64_t counted)
{
	/* At the front of the list. */
	client->table_next = client_table.clients;
	client_table.clients = client;

	/* Counted. */
	client->table_counted = counted;
	client_table.bytes += counted;
}

/* Takes a client off the list of the running (the table's mutex held). */
static void
table_unlink(
	struct wb_pdf_client *client)
{
	struct wb_pdf_client **link;

	/* The link that names it. */
	link = &client_table.clients;
	while (*link != NULL && *link != client)
		link = &(*link)->table_next;
	if (*link == client)
		*link = client->table_next;
}

/* Moves a client from the list to the finished ones (the table's mutex held). */
static void
table_finished(
	struct wb_pdf_client *client)
{
	/* Off the list of the running. */
	table_unlink(client);

	/* Kept until joined. */
	client->table_next = client_table.finished;
	client_table.finished = client;
}

/* Joins each finished client whose page's side has left, and frees it. */
static void
table_join_finished(
	void)
{
	struct wb_pdf_client *ready;
	struct wb_pdf_client *one;
	struct wb_pdf_client **link;
	int left;
	int error;

	/* Takes the ones that can be joined off the list. */
	error = table_lock();
	if (error != 0)
		return;

	ready = NULL;
	link = &client_table.finished;
	while (*link != NULL) {
		one = *link;
		left = portable_atomic_load(&one->page_left, PORTABLE_ACQUIRE);
		if (!left) {
			link = &one->table_next;
			continue;
		}
		*link = one->table_next;
		one->table_next = ready;
		ready = one;
	}

	table_unlock();

	/* Joins them outside the mutex. */
	while (ready != NULL) {
		one = ready;
		ready = one->table_next;
		wb_thread_join(&one->thread);
		wb_os_waker_close(one->waker);
		wb_mutex_destroy(&one->lock);
		free(one);
	}
}

/*
 * Takes a place among the helpers: 0; EAGAIN while one is being ended for
 * it (or the document was hidden meanwhile); EBUSY when every place is held
 * by a visible one.
 */
static int
table_take_slot(
	struct wb_pdf_client *client)
{
	struct wb_pdf_client *one;
	struct wb_pdf_client *victim;
	unsigned live;
	unsigned of_page;
	unsigned ending;
	unsigned ending_of_page;
	int page_full;
	int better;
	int error;

	/* Refuses a document hidden since the thread last looked: it takes no one's place. */
	error = table_lock();
	if (error != 0)
		return error;

	if (!client->table_visible) {
		table_unlock();
		return EAGAIN;
	}

	/* Counts the running helpers, and those already asked to end. */
	live = 0U;
	of_page = 0U;
	ending = 0U;
	ending_of_page = 0U;
	for (one = client_table.clients; one != NULL; one = one->table_next) {
		if (!one->table_has_child)
			continue;
		live++;
		if (one->table_evict)
			ending++;
		if (one->owner != client->owner)
			continue;
		of_page++;
		if (one->table_evict)
			ending_of_page++;
	}

	/* A free place. */
	if (live < client_table.limits.children_max && of_page < client_table.limits.page_children_max) {
		client->table_has_child = 1;
		client->table_waiting = 0;
		table_unlock();
		return 0;
	}
	client->table_waiting = 1;

	/* Those already ending make room enough: no other is asked. */
	if (live - ending < client_table.limits.children_max && of_page - ending_of_page < client_table.limits.page_children_max) {
		table_unlock();
		return EAGAIN;
	}
	page_full = 0;
	if (of_page >= client_table.limits.page_children_max)
		page_full = 1;

	/* The hidden helper to end: one without a password before one with, and the longest hidden. */
	victim = NULL;
	for (one = client_table.clients; one != NULL; one = one->table_next) {
		if (!one->table_has_child ||
		    one->table_evict ||
		    one->table_visible ||
		    one == client)
			continue;
		if (page_full && one->owner != client->owner)
			continue;
		better = 0;
		if (victim == NULL)
			better = 1;
		else if (victim->table_has_password && !one->table_has_password)
			better = 1;
		else if (victim->table_has_password == one->table_has_password && one->table_hidden_at < victim->table_hidden_at)
			better = 1;
		if (better)
			victim = one;
	}

	/* Asks it to end. */
	if (victim != NULL) {
		victim->table_evict = 1;
		wb_os_waker_ring(victim->waker);
		table_unlock();
		return EAGAIN;
	}

	table_unlock();

	/* One is already ending, or none can. */
	if (ending != 0U)
		return EAGAIN;
	return EBUSY;
}

/* Gives a place back and rings those who wait for one. */
static void
table_release_slot(
	struct wb_pdf_client *client)
{
	int error;

	/* The place. */
	error = table_lock();
	if (error != 0)
		return;

	client->table_has_child = 0;
	client->table_evict = 0;
	table_ring_waiting_locked();

	table_unlock();
}

/* Rings every client that waits for a place (the table's mutex held). */
static void
table_ring_waiting_locked(
	void)
{
	struct wb_pdf_client *one;

	/* Each waiting client looks again. */
	for (one = client_table.clients; one != NULL; one = one->table_next) {
		if (one->table_waiting)
			wb_os_waker_ring(one->waker);
	}
}

/*
 * Counts a document at its length.  When the total is over, the bytes of
 * documents put away are given up, the longest put away first, but only
 * when giving them up makes room enough.  Returns 1 when it does not fit.
 */
static int
table_account(
	struct wb_pdf_client *client,
	uint64_t length)
{
	struct wb_pdf_client *one;
	uint64_t releasable;
	int fits;
	int over;
	int error;

	/* The new count for this one. */
	error = table_lock();
	if (error != 0)
		return 1;

	client_table.bytes -= client->table_counted;
	client->table_counted = length;
	client_table.bytes += length;

	/* What the documents put away could give up. */
	releasable = 0U;
	for (one = client_table.clients; one != NULL; one = one->table_next) {
		if (one != client && one->table_suspended)
			releasable += one->table_counted;
	}

	/* Giving them all up may not be enough: then none is touched. */
	fits = 0;
	if (client_table.bytes - releasable <= client_table.limits.bytes_max)
		fits = 1;

	/* They give theirs up, one at a time, until this one fits. */
	while (fits && client_table.bytes > client_table.limits.bytes_max) {
		one = table_oldest_put_away_locked(client);
		if (one == NULL)
			break;
		client_table.bytes -= one->table_counted;
		one->table_counted = 0U;
		one->table_drop_bytes = 1;
		one->table_lost = 1;
		wb_os_waker_ring(one->waker);
	}

	over = 0;
	if (client_table.bytes > client_table.limits.bytes_max)
		over = 1;

	table_unlock();

	/* Reports whether this document does not fit. */
	return over;
}

/* The document put away longest, other than client, that still has bytes counted (the table's mutex held). */
static struct wb_pdf_client *
table_oldest_put_away_locked(
	const struct wb_pdf_client *client)
{
	struct wb_pdf_client *one;
	struct wb_pdf_client *oldest;

	/* The earliest of those that have something to give. */
	oldest = NULL;
	for (one = client_table.clients; one != NULL; one = one->table_next) {
		if (one == client ||
		    !one->table_suspended ||
		    one->table_counted == 0U)
			continue;
		if (oldest == NULL || one->table_suspended_at < oldest->table_suspended_at)
			oldest = one;
	}

	/* The one to give up first, or none. */
	return oldest;
}

/* Takes a client's bytes off the total (the table's mutex held). */
static void
table_drop_count(
	struct wb_pdf_client *client)
{
	client_table.bytes -= client->table_counted;
	client->table_counted = 0U;
}
