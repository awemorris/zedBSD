/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the asynchronous loader is made of: its constants, the states of a
 * request and the records of the loader (a request, a client, the loader,
 * the names looked up, the pool's idle connections and the memory cache's
 * entries).  loader.c and the files that carry other protocols for it
 * include this header; nothing else does.  The rules of who touches which
 * field are those said at each record.
 */

#ifndef KEILAND_BROWSER_NET_LOADER_PRIVATE_H
#define KEILAND_BROWSER_NET_LOADER_PRIVATE_H

#include "net/net.h"
#include "net/h2.h"
#include "net/h2-message.h"
#include "net/ws.h"
#include "base/os-net.h"
#include "base/os-system.h"
#include "base/thread.h"
#include "storage/records.h"

#include <stddef.h>
#include <stdint.h>

/* How long a request may make no progress, in milliseconds. */
#define LOADER_TIMEOUT		30000U

/* How long a connection to an address that has a successor may stay silent, in milliseconds. */
#define LOADER_CONNECT_STEP	2000U

/* The most redirects a request follows. */
#define LOADER_REDIRECTS	20

/* The largest response a request reads, in bytes. */
#define LOADER_MAX_RESPONSE	((size_t)256U * 1024U * 1024U)

/*
 * The most body bytes a request given away to be streamed (net_request_give) holds for its client to take, before the
 * loader stops reading it until they are taken.
 */
#define LOADER_STREAM_WAIT	((size_t)64U * 1024U * 1024U)

/* The bytes read from a connection at a time. */
#define LOADER_CHUNK		16384U

/* The most bytes of a response one step reads before it gives way to the other connections. */
#define LOADER_STEP_BYTES	((size_t)65536U)

/* What a step of a request returns when it read its share and has more to read. */
#define LOADER_YIELD		(-1)

/* The most connections open to one scheme, host and port at a time. */
#define LOADER_PER_HOST		6

/* How long an idle connection is kept, in milliseconds. */
#define LOADER_IDLE		30000U

/* The most bytes of bodies the memory cache keeps. */
#define LOADER_CACHE_MAX	((size_t)64U * 1024U * 1024U)

/* The longest place (scheme://host:port) a connection is kept for. */
#define LOADER_KEY_MAX		320U

/* How long the network thread waits at most when it could not poll every connection, in milliseconds. */
#define LOADER_CUT_WAIT		10

/* The most clients a loader has at once: the loader's own, one for each of 64 iframes' threads and one for each of 64 workers' threads. */
#define LOADER_CLIENTS_MAX	160U

/* The threads that look host names up. */
#define LOADER_RESOLVERS	4U

/* How long a host's addresses are kept after its lookup answered, in milliseconds. */
#define LOADER_NAME_TTL		60000U

/* The most host names whose addresses the loader keeps (lookups under way may pass it). */
#define LOADER_NAMES_MAX	128U

/* The deadline of a request that waits for a connection (it does not time out while it waits). */
#define LOADER_NEVER		((uint64_t)-1)

/* What the loader knows of a place's protocol (scheme://host:port). */
#define LOADER_PROTOCOL_UNKNOWN	0
#define LOADER_PROTOCOL_H1	1
#define LOADER_PROTOCOL_H2	2

/* The most places whose protocol is remembered (the least recently used is forgotten). */
#define LOADER_ORIGINS_MAX	256U

/* The most bytes of responses the requests of one HTTP/2 connection hold at once (the sum of their raw buffers). */
#define LOADER_H2_LINK_BYTES	((size_t)1024U * 1024U * 1024U)

/* The bytes taken from a session for one TLS write, kept until all are written (the TLS library's retry rule). */
#define LOADER_H2_WIRE		(16384U + 9U)

/* How long an HTTP/2 connection may carry no stream before a new stream on it also sends a PING, and how long its answer may take (milliseconds). */
#define LOADER_H2_PING_IDLE	10000U
#define LOADER_H2_PING_WAIT	3000U

/* The most times a request is sent again because the server refused its stream (REFUSED_STREAM), and for every HTTP/2 reason together (a GOAWAY's are not limited by the first). */
#define LOADER_H2_REFUSED_RETRIES	2
#define LOADER_H2_RETRIES_MAX		8

/* What the end of the request another waited for leaves it (net_request's unshared). */
#define LOADER_UNSHARED_NONE	0
#define LOADER_UNSHARED_ALONE	1
#define LOADER_UNSHARED_TAKE	2
#define LOADER_UNSHARED_FAILED	3

/*
 * How long a script's fetch waits for the answer of another of the same
 * URL that was asked and has not answered with its header lines (a long
 * poll), from when it began to wait or the other was asked, the later:
 * past it, it goes on its own (milliseconds).  Other kinds wait for the
 * header lines however long they take.
 */
#define LOADER_FOLLOW_WAIT	1500U

/* How the requests that waited for another's answer are let go (loader_release_followers). */
#define LOADER_FOLLOWERS_AGAIN	0
#define LOADER_FOLLOWERS_ENDED	1
#define LOADER_FOLLOWERS_FAILED	2

/*
 * A request's states.  LOADER_EXCHANGING is a request whose stream an
 * HTTP/2 connection (a link) carries: it has no socket of its own.
 * LOADER_CHANNEL is a WebSocket whose opening the server accepted: its
 * connection carries frames until it closes (loader-ws.c).
 */
enum loader_state {
	LOADER_READY,
	LOADER_WAITING,
	LOADER_RESOLVING,
	LOADER_CONNECTING,
	LOADER_HANDSHAKE,
	LOADER_SENDING,
	LOADER_RECEIVING,
	LOADER_EXCHANGING,
	LOADER_CHANNEL,
	LOADER_ENDED
};

/* What a name's lookup came to. */
enum loader_name_state {
	LOADER_NAME_PENDING,
	LOADER_NAME_READY,
	LOADER_NAME_FAILED
};

/*
 * A host and port the loader looks up: in the loader's list (most recently
 * used first) while it is linked.  The state says whether its lookup is
 * under way, answered (addresses, until expires on the loader's clock) or
 * failed.  refs counts the holders: the list while the name is linked, each
 * request that waits for the name or uses its addresses, and each walk of
 * the answers.  The network thread alone touches a name and its
 * references.
 */
struct loader_name {
	struct loader_name *next;
	char host[256];
	char port[16];
	int state;
	int linked;
	unsigned refs;
	struct wb_os_addresses *addresses;
	uint64_t expires;
};

/*
 * A lookup for a resolver's thread: the name it is for, the host and the
 * port; then the answer.  Jobs wait in the loader's queue and answers in
 * its list of results, both under its lock.  A resolver's thread touches
 * the host, the port, the addresses and the status, never the name, which
 * the network thread alone uses when it takes the answer.
 */
struct loader_job {
	struct loader_job *next;
	struct loader_name *name;
	char host[256];
	char port[16];
	struct wb_os_addresses *addresses;
	int status;
};

/*
 * An idle connection of the pool: the place it goes to (its key), its
 * socket and TLS, and since when it has been idle.
 */
struct loader_connection {
	struct loader_connection *next;
	char key[LOADER_KEY_MAX];
	wb_os_socket socket;
	struct net_tls *tls;
	uint64_t idle_since;
};

/*
 * A place whose protocol the loader learnt (the handshake's ALPN answer):
 * its key, the protocol (LOADER_PROTOCOL_H1 or LOADER_PROTOCOL_H2), and
 * when it was last used (loader_clock), by which the least recently used
 * is forgotten.  The network thread's own, in the loader's list.
 */
struct loader_origin {
	struct loader_origin *next;
	char key[LOADER_KEY_MAX];
	int protocol;
	uint64_t used_at;
};

struct net_request;

/*
 * One HTTP/2 connection (a link) to a place: its socket, TLS and session,
 * what its socket waits for (wants, and what TLS asked of the last read
 * and write), the bytes taken from the session for the write under way
 * (wire, wire_used of them, wire_sent written), how many requests' streams
 * it carries (streams), the requests whose streams ended during the last
 * receive and wait to be finished (done to done_last, linked by their
 * done_next, in the order they ended), the bytes of responses its
 * requests hold (held), since when it carries no stream (idle_since, 0
 * while it carries one), when it was last heard from (heard_at), and its
 * round as a request's (step_round, step_bytes, resume).  broke says the
 * session's receive refused what the server sent (a connection error),
 * preface_failed that it did so before the server's first SETTINGS (the
 * place does not speak HTTP/2 after all), served that a response came on
 * the link.  The network
 * thread's own, in the loader's list; a request on it points to it
 * (request->link).  dead is set once it failed or was closed: its socket,
 * TLS and session are gone, no request points to it, and the next
 * gathering of the wait frees it.  Whether it takes new streams is the
 * session's (h2_session_state, h2_session_can_submit), never a copy.
 */
struct loader_link {
	struct loader_link *next;
	struct net_loader *loader;
	char key[LOADER_KEY_MAX];
	wb_os_socket socket;
	struct net_tls *tls;
	struct h2_session *session;
	unsigned wants;
	unsigned read_wants;
	unsigned write_wants;
	int dead;
	uint8_t wire[LOADER_H2_WIRE];
	size_t wire_used;
	size_t wire_sent;
	size_t streams;
	struct net_request *done;
	struct net_request *done_last;
	size_t held;
	uint64_t idle_since;
	uint64_t heard_at;
	uint64_t ping_deadline;
	int broke;
	int preface_failed;
	int served;
	uint64_t step_round;
	size_t step_bytes;
	int resume;
};

/*
 * A response of the memory cache: its URL (the key), what it gives back
 * (the Content-Type, the body and the header lines), its ETag, when it was
 * stored or last revalidated, and how long it stays fresh (max-age in seconds, -1 for
 * none; no_cache revalidates it every time).
 *
 * The time is kept twice: stored_at on the loader's monotonic clock, and
 * stored_wall on the wall clock (milliseconds since 1970 UTC, which is
 * what the persistent cache's record keeps).  An entry read from the
 * persistent cache has no meaningful stored_at (the monotonic clock does
 * not span runs), so wall_clock is set and its age is the wall clock's;
 * a revalidation gives it a new stored_at and clears wall_clock.
 */
struct loader_entry {
	struct loader_entry *next;
	char *url;
	struct wb_buffer content_type;
	struct wb_buffer body;
	struct wb_buffer etag;

	/* The header lines kept: those of the response but the ones a cache does not keep. */
	struct wb_buffer headers;
	uint64_t stored_at;
	int64_t stored_wall;
	int wall_clock;
	long max_age;
	int no_cache;

	/*
	 * What the response varies on: a line "name: value" (the name in lower case, the value the request had) for each header
	 * the response's Vary names but Accept-Encoding, which every request of the loader sends the same, and for Authorization
	 * when the request had it though the Vary does not name it; empty when it varies on nothing else.  An entry with a key is
	 * kept in memory only.
	 */
	struct wb_buffer vary;
	int memory_only;

	/*
	 * Whether the request it answered went with its cookies; it answers only a request that does too.  One that went without
	 * is kept in memory only (the persistent cache keeps only those that went with them).
	 */
	int credentialed;
};

/*
 * What the network thread keeps to hand a response over while it is still
 * coming (loader_progress): whether the head went (head), whether the rest
 * is left to the callback of the request's end (off: the response is of a
 * kind that is not handed over in parts, or something in it could not be
 * decoded), how its body is cut (chunked, with chunks the walk through
 * them; left, of a body cut by its length, how many bytes are still taken), the
 * content coding (a NET_HTTP_CODING_*, with the inflater in inflater until
 * z_end says it saw the end of its stream; a gzip body's header waits in
 * pending until it is whole; a coding net_decoder_knows has its decoder in
 * decoder instead), how far of the raw bytes the
 * walk has gone (at) and how many bytes it has handed over (handed).  For
 * an HTTP/2 request body_start is where its body begins in the raw bytes
 * (once its header lines are whole).  All the network thread's; a request
 * that starts again clears it.
 */
struct loader_decode {
	int head;
	int off;
	int chunked;
	struct net_http_chunks chunks;
	size_t left;
	int coding;
	void *inflater;
	struct net_decoder *decoder;
	int z_end;
	size_t at;
	size_t handed;
	size_t body_start;
	struct wb_buffer pending;
};

/*
 * What a request that opens a WebSocket keeps (a request's channel; NULL
 * for any other): the Origin it names, the subprotocols asked (NULL for
 * none), the key of the handshake, whether the server accepted it (the
 * client was told then), and, under the loader's lock, the news for the
 * client, first to last, which its dispatch takes (net_request_take_socket).
 * Then the frames: what is read of the server's (reader), what is to be
 * written (the network thread's own urgent frames, a pong or the answer to a
 * close, before those the client queued in out; wire is the one being
 * written and wire_sent how much of it went), whether a close frame went
 * (close_sent) and came (close_got, with its code, 0 for none, and reason),
 * whether a close is waiting to be written (closing), asked: the client
 * queued something since the network thread looked, and close_asked: a close
 * among it.  news_bytes is how many bytes of messages the client has not
 * taken yet, and paused: there are too many, so nothing is read until it
 * takes them.  out, asked, close_asked, the news, news_bytes, paused and
 * opened are under the loader's lock; the rest is
 * the network thread's once the request is handed over, and read by the
 * callback of the request's end.
 */
struct loader_socket {
	char *origin;
	char *protocols;
	char key[25];
	int opened;
	struct net_socket_event *news;
	struct net_socket_event *news_last;
	struct ws_reader reader;
	struct loader_socket_chunk *urgent;
	struct loader_socket_chunk *wire;
	size_t wire_sent;
	int close_sent;
	int close_got;
	int closing;
	int code;
	struct wb_buffer reason;
	struct loader_socket_chunk *out;
	struct loader_socket_chunk *out_last;
	int asked;
	int close_asked;
	size_t news_bytes;
	int paused;
};

/* One frame on its way out: its bytes, how much of a message's payload it holds, and whether it is the close frame. */
struct loader_socket_chunk {
	struct loader_socket_chunk *next;
	size_t payload;
	int closes;
	struct wb_buffer bytes;
};

/*
 * One request: its number, the URL it asks for now (after the redirects so
 * far), its state and connection (the addresses and the index of the one
 * tried now, the socket,
 * TLS, and what the socket must become ready for; the place it goes to,
 * whether the connection came from the pool and whether a kept connection
 * was replaced already), the request's text and how much of it went, the
 * response's bytes so far and how far they frame it, the cache entry it
 * revalidates (or NULL), when it times out (on the loader's monotonic
 * clock, in milliseconds), and its callback.  error, response and reason
 * (the TLS failure's) are the outcome the callback reads.
 *
 * Who touches what: the caller's thread fills the request and hands it to
 * the network thread through the loader's incoming list; from then on the
 * network thread alone runs it (the state, the connection, cancelled and
 * retired), until it hands it back through the completed list.  The
 * caller's thread alone reads delivered, dropped, uncounted (the
 * request does not count among its client's pending ones) and kept (it
 * goes on when what made it goes), and frees the request.  asked_cancel is under the loader's lock.  queue_next links the
 * request in whichever of the incoming, ended and completed lists holds
 * it.  The client it belongs to, the navigation's epoch it was made in and
 * whether it is waited for are fixed when it is made; its links in the
 * client's list of live requests (live_prev, live_next) and finished (it
 * ended, for a waited one) are under the loader's lock; aborted is the
 * client's thread's (what asked_cancel said when the request came back).
 * timing is when its steps happened (the network thread writes it; it is
 * read once the request has ended).  The network thread's own besides:
 * wait_order is the place of the request among those waiting for their
 * place (the order they began to wait in), step_round the round of the
 * loader's last step of it, step_bytes how much of the response that step
 * read, and resume that the step gave way with more to read; name is the
 * name its lookup waits for or whose addresses it connects to (the
 * request's addresses are the name's, borrowed), which the network thread
 * lets go of when the connection is made or the request closes.
 *
 * Over HTTP/2 (the network thread's own too): offer is what the TLS
 * handshake of the connection the request opens offers in ALPN (a
 * NET_TLS_OFFER_*); link is the HTTP/2 connection that carries the
 * request's stream (stream its identifier) while it is LOADER_EXCHANGING,
 * else NULL; h2 is the request's fields, from its submission until its
 * stream ends or is cancelled (the session borrows the body from the
 * request's text meanwhile, so the text is not made again until then);
 * final_seen says the final response's first field came; end is how the
 * stream ended (h2_end), error_seen what the calls of the session found
 * that ends the request (EFBIG, ENOMEM; 0 for none); done_queued says the
 * request is on its link's done list (linked by done_next); owed counts
 * the content bytes given to it that the session has not been told of
 * (h2_session_consume); progress is the session's progress of the stream
 * last seen (h2_session_progress), by which its time out moves; lost says
 * the connection failed under the stream (it did not end by itself);
 * refused_retries and h2_retries count how many times the request was
 * sent again for a refused stream and for any HTTP/2 reason.
 *
 * What the request does with the cache (loader_cache_use): whether it may
 * write it (cache_write) and read it (cache_read), the mode it works by
 * (cache_mode: the one the script gave, or no-cache when its own
 * Cache-Control says max-age=0), the mode the script gave (cache_given),
 * and whether the script's own conditional lines make it say max-age=0
 * (conditional).  validator_sent is set while the loader's own If-None-Match
 * (validating's) went with the request last sent: the entry may go before
 * the answer.  awaits is the request of the same URL whose answer it
 * waits for (loader_leader; the network thread's), NULL for none, and
 * unshared what that request left it, at its end or before (its header
 * lines said the cache will not keep its answer, or this one waited past
 * LOADER_FOLLOW_WAIT; then always ALONE): LOADER_UNSHARED_NONE (it may
 * wait for another), LOADER_UNSHARED_ALONE (it goes on its own),
 * LOADER_UNSHARED_TAKE (on its own, the kept answer taken as it is unless
 * it asks to be validated each time) or LOADER_UNSHARED_FAILED (it fails as
 * that request did, and so do those waiting for it).  TAKE is given only
 * when that request's answer was a 200: loader_cache_store takes the URL's
 * older entry out before it decides whether to keep the 200, so the entry
 * then found is that answer (a change of the store must keep this true).
 * follow_since is when it began to wait for that request (loader_clock).
 * Of the exchange under way (each start of the request clears them):
 * asked_at is when the request went out (loader_clock; 0 before), heard
 * says its final answer's header lines came, and unkept says those lines
 * tell that the cache will not keep the answer for those waiting for it
 * to take (loader_heard): those then go on their own, and no other comes
 * to wait for it.
 *
 * Of the response handed over in parts (net_loader_client_send_progress):
 * on_progress is the callback (NULL for none; fixed when it is made, and
 * read by the network thread), teller the one the dispatch calls (the same
 * until the request is given to another client, net_request_give) and
 * decode what the network thread keeps for it.  Under the loader's lock:
 * progress_queued says the request is on its client's progressed list
 * (linked by progress_next), given_head says the head is waiting (1) or was
 * taken (2) with given_status, given_redirects, given_opener_policy_hops,
 * given_origin_changes, given_headers, given_url and given_timing
 * (the request's times when the head was handed over), and given_bytes the
 * body bytes that came since the callback last took them.
 * Of the request's own body that went out: sent_told is how many bytes of it
 * were handed over at the most (the network thread's own; it only grows, a
 * start again does not take it back), and under the lock given_sent is the
 * last of them and given_sent_moved says the callback has not taken it.
 */
struct net_request {
	struct net_loader *loader;
	struct net_loader_client *client;
	struct net_request *live_prev;
	struct net_request *live_next;
	uint64_t epoch;
	int waited;
	/* Its client's thread is in net_request_wait for it (the loader's lock); a client that refuses waits ends it too. */
	int waiting;
	int finished;
	int aborted;
	struct net_request *next;
	struct net_request *queue_next;
	uint64_t number;
	int state;
	int cancelled;
	int retired;
	int asked_cancel;
	int delivered;
	int dropped;
	int uncounted;
	int kept;
	struct net_url url;
	int redirects;
	/* What each redirect's next URL is asked of before it is followed (net_send), and the URL one was refused at. */
	int (*hop_check)(const char *rules, const struct net_url *next);
	char *hop_rules;
	struct wb_buffer hop_stopped;
	struct loader_name *name;
	struct wb_os_addresses *addresses;
	size_t address_index;
	size_t address_count;
	wb_os_socket socket;
	struct net_tls *tls;
	unsigned wants;
	char key[LOADER_KEY_MAX];
	int reused;
	int retried;
	struct wb_buffer request;
	size_t sent;
	struct wb_buffer raw;
	struct net_http_framing framing;
	/* The bytes of interim responses taken out of raw so far. */
	size_t interim_bytes;
	struct loader_entry *validating;
	int revalidated;
	int validator_sent;
	uint64_t deadline;
	uint64_t connect_deadline;
	net_request_done done;
	void *context;
	int error;
	struct net_response response;
	char reason[NET_TLS_REASON_MAX];
	int kind;
	char *method;
	char *headers;
	char *referrer;
	int referrer_policy;
	/* What its SameSite cookies are judged by (net_send), and the context of the hop being sent (a NET_COOKIE_*). */
	char *cookie_site;
	char *cookie_initiator;
	int cookie_top_level;
	int from_secure;
	/* A document's POST (net_send): the origin its Origin line names (owned, NULL: none), and whether it is sent at most once. */
	char *origin;
	int once;
	int cookie_context;
	/* What Sec-Fetch-* say of it (net_send). */
	int mode;
	int frame;
	int scripted;
	int worker;
	int track;
	/* Whether it waits for a place behind the others (net_send; the network thread clears it once urged), and whether its urge was asked (under lock). */
	int speculative;
	int asked_urge;
	/* How far behind the other images an image waits for a place (net_send; the network thread's), and what was asked since and whether anything was (under lock). */
	int background;
	int asked_background;
	int asked_place;
	/* The time on the loader's clock by which it ends (0: none): as asked (under lock), and the network thread's copy (net_request_expire). */
	uint64_t asked_expiry;
	uint64_t expiry;
	/* The urgency its HTTP/2 stream was last given (RFC 9218; the network thread's). */
	unsigned urgency;
	unsigned char *body;
	size_t body_length;
	int has_body;
	int credentials;
	int cookies_off;
	/* Whether the cookies of the answer under way were kept as its header lines came (loader_heard; the network thread's). */
	int cookies_kept;
	int redirect_manual;
	int cache_write;
	int cache_read;
	int cache_mode;
	int cache_given;
	int conditional;
	struct net_timing timing;
	uint64_t wait_order;
	uint64_t step_round;
	size_t step_bytes;
	int resume;
	int offer;
	struct loader_link *link;
	uint32_t stream;
	struct h2_request h2;
	int final_seen;
	struct h2_end end;
	int error_seen;
	int done_queued;
	struct net_request *done_next;
	size_t owed;
	uint64_t progress;
	int lost;
	int refused_retries;
	int h2_retries;
	struct net_request *awaits;
	int unshared;
	uint64_t follow_since;
	uint64_t asked_at;
	int heard;
	int unkept;
	net_request_progress on_progress;
	net_request_progress teller;
	struct loader_decode decode;
	struct net_request *progress_next;
	int progress_queued;
	int given_head;
	int given_status;
	int given_redirects;
	int given_opener_policy_hops;
	int given_origin_changes;
	struct wb_buffer given_headers;
	struct wb_buffer given_url;
	struct wb_buffer given_bytes;
	struct net_timing given_timing;
	size_t sent_told;
	size_t given_sent;
	int given_sent_moved;
	/*
	 * A request given away to be streamed (streaming, under lock): what of its body is decoded is dropped from raw, the
	 * end gives no body, and while its client has too much to take (paused, under lock) the network thread holds it back
	 * (held, the network thread's).
	 */
	int streaming;
	int paused;
	int held;
	/* The WebSocket it opens (NULL for any other request). */
	struct loader_socket *channel;
};

/*
 * One client of a loader: the requests it made that are not freed yet
 * (live, live_count), those that ended and wait for its thread (completed
 * to completed_last), those whose response came in part and wait for its
 * thread to take what came (progressed to progressed_last, each once, in
 * the order the news came), whether it was told of them (notified), how many of
 * the network thread's calls of its notify are under way (telling), and
 * whether it closes (closing): all under the loader's lock, with the
 * clients' list (next).  Its thread's own: the notify function and context
 * (fixed when it is opened), how many requests it started that have
 * neither ended to it nor been cancelled (pending), and the epoch its
 * requests are made in.  own says it is the loader's own, which lives in
 * the loader.
 */
struct net_loader_client {
	struct net_loader *loader;
	struct net_loader_client *next;
	struct net_request *live;
	size_t live_count;
	struct net_request *completed;
	struct net_request *completed_last;
	struct net_request *progressed;
	struct net_request *progressed_last;
	int notified;
	int telling;
	int closing;
	int tell;
	net_loader_notify notify;
	void *notify_context;
	size_t pending;
	uint64_t epoch;
	int own;
	/* No request made to be waited for starts any more: its thread is asked to end, and may not stop at a wait. */
	int waits_refused;
};

/*
 * The loader.
 *
 * The network thread's own: the requests it runs (requests), the ones
 * that ended since it last handed them over (ended to ended_last, in the
 * order they ended), the pool of idle connections, the memory cache (most
 * recently used first) with the bytes of its bodies, the next request's
 * number, the next place in the order of the waiting requests (next_wait),
 * the round of the network thread (round), the items of its wait (items,
 * room for items_capacity), whether net_loader_ring rang since the
 * caller was last told (rang), and whether a response came in part since it
 * last told the clients (progress_news).
 *
 * The names looked up (names, most recently used first, name_count of
 * them) are the network thread's, as are the HTTP/2 connections (links)
 * and the places whose protocol is known (origins, origin_count of them).
 * While hold_release is set, loader_release_place starts nothing (a
 * request that ends other requests lets them end before any other starts).
 *
 * The resolvers' threads have the queue of jobs (jobs to jobs_last, in the
 * order they were made), the list of answers and resolver_stopping under
 * resolver_lock (resolver_wake tells them a job is there), and ring the
 * answers waker for each answer.
 *
 * Under lock, the clients' threads and the network thread meet: the
 * requests started and not yet taken by the network thread (incoming),
 * whether a cancel was asked of a running request (cancel_asked) and
 * whether an urge was (urge_asked), whether a time to end by was set (expiry_asked), the
 * clients (clients, the loader's own first; each with its requests ended
 * and not yet taken), whether net_loader_ring was called since the network
 * thread last looked (rung), and whether the network thread is to stop.
 * changed is broadcast when a client is told of news, a waited request
 * finishes, or a closing client's request or call of its notify ends.
 * Ringing the control waker wakes the network thread from its wait.
 *
 * The thread that made the loader has its own client (own), and sets the
 * cookie jar of the requests (cookies, set before the first request and
 * read by the network thread; the jar has its own lock) and the persistent
 * cache behind the memory cache (disk, set and read the same way; NULL for
 * none, with its own lock).
 */
struct net_loader {
	struct net_request *requests;
	struct net_request *ended;
	struct net_request *ended_last;
	struct loader_connection *idle;
	struct loader_entry *cache;
	size_t cache_bytes;
	uint64_t next_number;
	uint64_t next_wait;
	uint64_t round;
	struct wb_os_poll_item *items;
	size_t items_capacity;
	int rang;
	int progress_news;
	struct loader_name *names;
	size_t name_count;
	struct loader_link *links;
	struct loader_origin *origins;
	size_t origin_count;
	int hold_release;
	struct wb_thread resolvers[LOADER_RESOLVERS];
	struct wb_mutex resolver_lock;
	struct wb_cond resolver_wake;
	struct loader_job *jobs;
	struct loader_job *jobs_last;
	struct loader_job *answers;
	int resolver_stopping;
	struct wb_os_waker *answers_waker;
	struct wb_thread thread;
	struct wb_mutex lock;
	struct wb_cond changed;
	struct net_request *incoming;
	struct net_request *incoming_last;
	struct net_loader_client *clients;
	size_t client_count;
	int cancel_asked;
	/* Whether a client queued something to write on a WebSocket, or asked for news it has left to be told again. */
	int socket_asked;
	int news_asked;
	int urge_asked;
	int expiry_asked;
	int rung;
	/* Whether a client took what a paused request held, for the network thread to read it on. */
	int resume_asked;
	int stopping;
	struct wb_os_waker *control;
	struct net_loader_client own;
	struct net_cookie_jar *cookies;
	struct net_cache *disk;
};

/*
 * What loader.c does for loader-h2.c (the network thread calls them).
 *
 * loader_clock: the loader's monotonic clock, in milliseconds.
 * loader_begin: starts a request at its URL (or again, after a wait or a
 *   redirect); 0 or why it cannot start (the caller ends it).
 * loader_heard: notes that a request's final answer's header lines came
 *   (raw, the response's first length bytes, has them all): whether the
 *   cache will keep it decides whether those waiting for it go on their own;
 *   the cookies it sets are kept then.
 * loader_finish: finishes a response whose raw bytes are whole (parsed,
 *   ended, or started again at a redirect's Location); 0, EAGAIN (started
 *   again), or why it failed (the caller ends the request).
 * loader_end: ends a request with an outcome and hands it back.
 * loader_poke: wakes the network thread from its wait (any thread calls it).
 * loader_prepare: makes a request's text and clears what it read.
 * loader_method_safe: whether a request is a GET or a HEAD, which asks the
 *   server to change nothing and does no harm sent twice.
 * loader_wait: makes a request wait for its place (counted says it waits
 *   for the place's limit of connections, which the statistics count).
 * loader_release_place: starts the request that waits for a place and goes
 *   first.
 * loader_release_waiters: starts the requests that wait for a place, in
 *   their order, until one has to wait again.
 */
uint64_t loader_clock(void);
int loader_lines_next(const char **cursor, const char *name, size_t name_length, const char **value, size_t *length);
int loader_lines_token(const char *lines, const char *name, const char *token);
int loader_start(struct net_loader_client *client, const char *url, int kind, const struct net_send *send, int waited, net_request_done done, net_request_progress progress, void *context, const struct net_socket_open *channel, struct net_request **request);
int loader_begin(struct net_request *request);
void loader_heard(struct net_request *request, const unsigned char *raw, size_t length);
int loader_finish(struct net_request *request);
void loader_end(struct net_request *request, int error);
void loader_poke(struct net_loader *loader);
int loader_prepare(struct net_request *request);
int loader_method_safe(const struct net_request *request);
void loader_wait(struct net_request *request, int counted);
void loader_release_place(struct net_loader *loader, const char *key);
void loader_release_waiters(struct net_loader *loader, const char *key);

/*
 * What loader-progress.c does for loader.c and loader-h2.c (the network
 * thread calls them).
 *
 * loader_progress: hands over what a request's response is so far (body_start
 *   is where the body begins in its raw bytes, the response's header lines
 *   being whole): the head the first time, then the body decoded since, to
 *   the client's progressed list.  0, or ENOMEM (the request fails).
 * loader_progress_sent: hands over how many bytes of the request's own body
 *   went out (sent, from the body's first byte), to the client's progressed
 *   list; nothing when the request is told of no progress, has no body, was
 *   told of its head already, or that many were handed over.
 * loader_progress_reset: clears what a request keeps of the response it
 *   starts again; ECONNRESET when the head was handed over already (the
 *   callback cannot be told of a second response).
 * loader_progress_release: lets go of what a request keeps for it.
 */
int loader_progress(struct net_request *request, size_t body_start);
void loader_progress_queue(struct net_request *request, struct net_loader_client *client);
void loader_progress_sent(struct net_request *request, size_t sent);
int loader_progress_reset(struct net_request *request);
void loader_progress_release(struct net_request *request);

/*
 * What loader-ws.c does for loader.c (the network thread calls them; the
 * channel is the request's).
 *
 * loader_ws_open: makes the channel of a new request, with the key of its
 *   handshake; 0 or why not.
 * loader_ws_prepare: writes the request that opens the WebSocket.
 * loader_ws_answer: judges the head of the server's answer; 0 (the
 *   connection carries frames from now on) or why the opening failed, told
 *   in the request's reason.
 * loader_ws_step: moves the frames of an open WebSocket on.
 * loader_ws_leave: says goodbye on an open one that is about to be closed.
 * loader_ws_release: lets go of the channel.
 */
int loader_ws_open(struct net_request *request, const struct net_socket_open *open);
int loader_ws_prepare(struct net_request *request, struct wb_buffer *out);
int loader_ws_answer(struct net_request *request);
int loader_ws_step(struct net_request *request);
void loader_ws_leave(struct net_request *request);
void loader_ws_release(struct net_request *request);

/*
 * What loader-h2.c does for loader.c (the network thread calls them).
 *
 * loader_h2_origin: the protocol known for a place (LOADER_PROTOCOL_*);
 *   using it makes it the most recently used.
 * loader_h2_remember: notes a place's protocol (the least recently used
 *   place is forgotten past LOADER_ORIGINS_MAX; without memory nothing is
 *   noted).
 * loader_h2_usable: the place's link that takes new streams (alive and
 *   OPEN), or NULL.
 * loader_h2_opening: whether another request than except opens an HTTP/2
 *   connection to the place (it offers h2 and is past waiting, before its
 *   handshake ended).
 * loader_h2_links: the links alive, of a place (key) or of all (NULL).
 * loader_h2_promote: makes the connection of a request whose handshake
 *   settled on h2 a link, and sends the request over it; 0 or why not
 *   (the request keeps its connection and the caller ends it).
 * loader_h2_attach: sends a request as a new stream of a link; 0 (sent,
 *   waiting, or started again elsewhere) or why it cannot go (the caller
 *   ends it).
 * loader_h2_detach: takes a request off its link without finishing it
 *   (its stream cancelled when cancel is 1).
 * loader_h2_reprioritize: tells the server the priority of a request's
 *   stream when it differs from the one the stream was last given.
 * loader_h2_gather: lists each live link's socket after count items, as
 *   many as there is room for; returns the new count and sets *cut when a
 *   link was left out.
 * loader_h2_resume: steps the links that gave way at the last round.
 * loader_h2_ready: steps the link whose socket the wait found ready (once
 *   a round); 1 when the socket is a link's, else 0.
 * loader_h2_watch: moves a request's time out while its stream makes
 *   progress, and ends it when it has made none in time.
 * loader_h2_expire: closes the links without a stream idle since before a
 *   time (LOADER_NEVER: all of them) and those that drain without a stream.
 * loader_h2_earliest: the earliest time a link must be looked at (its idle
 *   end; 0 when one gave way), or earliest when none is sooner.
 * loader_h2_release: frees the dead links, or, when all is 1 (the loader
 *   ends), every link and the places' protocols.
 * loader_h2_opener_failed: a request that was opening an HTTP/2 connection
 *   to a place ended with an error before its handshake did: the requests
 *   that wait for that connection end with the same error, unless the
 *   place has a link by now or is known to speak HTTP/1.1 (they go on by
 *   the usual ways).
 */
int loader_h2_origin(struct net_loader *loader, const char *key);
void loader_h2_remember(struct net_loader *loader, const char *key, int protocol);
struct loader_link *loader_h2_usable(struct net_loader *loader, const char *key);
int loader_h2_opening(const struct net_loader *loader, const char *key, const struct net_request *except);
size_t loader_h2_links(const struct net_loader *loader, const char *key);
int loader_h2_promote(struct net_request *request);
int loader_h2_attach(struct net_request *request, struct loader_link *link);
void loader_h2_detach(struct net_request *request, int cancel);
void loader_h2_unpause(struct net_request *request);
void loader_h2_reprioritize(struct net_request *request);
size_t loader_h2_gather(struct net_loader *loader, size_t count, int *cut);
void loader_h2_resume(struct net_loader *loader);
int loader_h2_ready(struct net_loader *loader, wb_os_socket socket);
void loader_h2_watch(struct net_request *request, uint64_t now);
void loader_h2_expire(struct net_loader *loader, uint64_t now);
uint64_t loader_h2_earliest(const struct net_loader *loader, uint64_t earliest);
void loader_h2_release(struct net_loader *loader, int all);
void loader_h2_opener_failed(struct net_request *opener, int error);

#endif
