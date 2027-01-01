/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The frames of other agents of a view of its own threads (view/remote.h).
 *
 * A frame (struct view_remote) is made by its iframe's first response of
 * another origin, on the thread of its parent's document holding the
 * view's agent, and ended by that agent's holder (the iframe left its
 * document, shows a document of the view's agent again, or its page is put
 * away).  It is reached by its number, which no other frame of the view
 * ever has.
 *
 * The frames of one page whose documents have one origin are of one agent:
 * a cluster (struct view_cluster), which has the thread, the heap their
 * pages live in, the agent and the loader's client.  A document of an
 * opaque origin has a cluster to itself.  A frame that is given a response
 * of another origin keeps its number and what its parent knows of it and
 * moves to that origin's cluster: its old cluster's thread destroys the
 * page it shows and hands the frame over.  Only a cluster's thread touches
 * its frames' pages, and it alone takes a frame out of the cluster.  A
 * cluster ends with the last frame that is to be in it: the holder of the
 * view's agent ends it (an ended frame's page is gone then), or finds it
 * ended later when its last frame moved away.  A frame that ends while
 * others of its cluster live is not waited for: the cluster's thread, which
 * may be running one of the others, destroys its page at its next round.
 *
 * Locks: the frames' lock (struct view_remotes's) guards the lists of the
 * frames and of the clusters, the queue to the view's agent (up), each
 * frame's attachment, its cluster, the size its parent gives it, its scene,
 * what the view's text input is told of its field (text), and what its
 * proxies read (its frames' count; its parent's and top's); a
 * frame's lock guards its inbox (the responses it is to show, the messages
 * and the inputs for it); a cluster's lock guards its members, its wake,
 * the agent and the frame whose task runs, and what a settle reads of it
 * (its round under way, its next work's time, its requests, whether a
 * settle waits for it).  They are taken in that order, the frames', a
 * frame's, a cluster's, and never two of a kind; a frame's thread
 * (frames.c's) is woken under the frames' lock, and the loader's lock is
 * taken under any of them.  The element, the page and the runner of its
 * parent are the view's agent's: read by its holder only.  The registry of
 * the message ports that cross agents (ports.c) is guarded by the frames'
 * lock too; the messages for its ends at home go through the queue to the
 * view's agent (up) or a frame's inbox.
 *
 * A cluster's thread waits for its frames' inboxes or their next timer, and
 * runs a round: for each frame the responses it is to show (its page made
 * anew for each), the messages and the inputs; the callbacks of the
 * cluster's requests; then for each frame its timers and images, the
 * navigation its script asked for (to its parent's agent, whose frame-load
 * does it: a document of the parent's origin goes back into the parent's
 * agent), and its page laid out, painted and committed when it changed,
 * which wakes the drawing.  What a frame's scripts left ready in the pages
 * of the others (a script or a frame inserted there) is run after each such
 * turn, as those frames' own work.
 */

#include "view/remote.h"
#include "view/authenticate.h"
#include "view/clipboard.h"
#include "view/frames.h"
#include "view/locks.h"
#include "view/opener.h"
#include "view/ports.h"
#include "view/worker.h"
#include "view/front.h"
#include "view/stats.h"
#include "page/page.h"
#include "bind/internal.h"
#include "bind/webgl.h"
#include "bind/webgpu.h"
#include "base/base.h"
#include "base/os-time.h"
#include "base/stats.h"
#include "base/thread.h"
#include "net/net.h"
#include "storage/instance.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How long one round dispatches the network's news, in nanoseconds (the rest at the next round). */
#define REMOTE_DISPATCH_NS	50000000ULL

/* The longest a frame's thread waits without a timer, in milliseconds (a wake comes sooner). */
#define REMOTE_WAIT_MAX		1000U

/* The most entries a frame's inbox holds (a message more is dropped). */
#define REMOTE_INBOX_MAX	65536U

/* The most input entries held on a frame while a paste waits for the program's answer. */
#define REMOTE_PASTE_HELD_MAX	256U

/* The most entries the queue to the view's agent holds before a message (a window's or for a message port's end) or a navigation is refused. */
#define REMOTE_UP_MAX		65536U

/* The most bridges to other views' message ports one view has at once. */
#define REMOTE_BRIDGES_MAX	1024U

/* The console line of a message port whose bridge to another view was cut by a message that could not go. */
#define REMOTE_PORT_CUT		"A port to another window was closed: a message posted on it could not be sent."

/* How long an animation frame of a page with nothing new to draw waits for its chance, in nanoseconds (no present comes for it). */
#define REMOTE_FRAME_NS		16000000ULL

/* How long a scroll of a frame's page rests before what it brought under the mouse is told of it, in nanoseconds. */
#define REMOTE_OVER_REST_NS	100000000ULL

/* How long a cluster waits before it tries again to hand over a frame that no memory was left for, in nanoseconds. */
#define CLUSTER_RETRY_NS	100000000ULL

/* The collections a cluster makes after pages that went take at most one part in this many of its time. */
#define CLUSTER_COLLECT_SHARE	20U

/* How long the end of a cluster waits for its thread before it asks the task that runs then to end too, in milliseconds. */
#define CLUSTER_END_WAIT	20U

/* How far a button may go from its press, in the frame's pixels, and its release still be a click (as in the view). */
#define REMOTE_CLICK_SLOP	4

/* The size of a frame its parent has not given one yet, in CSS pixels (an iframe's default size; the zoom makes them device pixels). */
#define REMOTE_DEFAULT_WIDTH	300.0f
#define REMOTE_DEFAULT_HEIGHT	150.0f

/* How long a press, a finger's tap or a key in a frame lets it ask for full screen, in nanoseconds (as long as a user's activation). */
#define REMOTE_PRESS_LASTS_NS	5000000000ULL

/* What waits in a frame's inbox. */
enum remote_entry_kind {
	REMOTE_ENTRY_LOAD,
	REMOTE_ENTRY_MESSAGE,
	REMOTE_ENTRY_POINTER,
	REMOTE_ENTRY_KEY,
	REMOTE_ENTRY_PORT,
	REMOTE_ENTRY_BEFOREUNLOAD,
	REMOTE_ENTRY_TRAVERSE,
	REMOTE_ENTRY_TOUCH,
	REMOTE_ENTRY_SCROLL,
	REMOTE_ENTRY_AUTHENTICATOR,
	REMOTE_ENTRY_FOCUS,
	REMOTE_ENTRY_TEXT,
	REMOTE_ENTRY_CLIPBOARD,
	REMOTE_ENTRY_FULLSCREEN,
	REMOTE_ENTRY_FRAGMENT
};

/*
 * One entry of a frame's inbox: a response to show (url, mime, body), a
 * message (its tape, the sender's origin, the origin it may go to and what
 * the sender is to the frame: its parent or top, or a window its number names, found among the frames of its parent
 * (source_via BIND_REMOTE_PARENT) or its top (BIND_REMOTE_TOP)), a message for a message port at home in the
 * frame (its tape, the end's number and the message's number), a pointer's input (type, pointer)
 * or a key's (type, key, code, text, repeat, modifiers, history, navigation), or a finger's (touch, contact, pointer; the
 * serial of a press whose answer the view waits for, 0: it waits for none), or a step of the program's scroll gesture
 * (touch, a REMOTE_SCROLL_; contact, the gesture's number; pointer), or a beforeunload asked
 * for (its serial), or a traversal to an entry of the frame's history (its handle), or whether the frame has the focus
 * of the view's page and the view its program's (held, focused), and whether Tab goes into the frame (enter: 1 forward,
 * -1 backward), or an authenticator's answer (the request's number in serial), or an input method's text (op, a
 * VIEW_TEXT_; text, begin and cursor for a composing, before and after for a commit; the session of the field it was
 * made for; its number in serial), or a state of the full screen the frame's document asked for (fullscreen),
 * or a move to a fragment of the frame's document (url; the element's generation in serial; handle 1 when the
 * element's source names it; op 1 when its history entry is replaced).
 */
struct remote_entry {
	int kind;
	/* The number of the cluster a response is for: another drops it, as a later response moved the frame on. */
	uint64_t cluster;
	char *url;
	char *mime;
	size_t mime_length;
	unsigned char *body;
	size_t length;
	char *ancestor_urls;
	size_t ancestor_urls_length;
	char *ancestor_origins;
	size_t ancestor_origins_length;
	char *ancestor_list;
	size_t ancestor_list_length;
	/* The response's header lines, which its Content-Security-Policies are read from (NULL for none). */
	char *headers;
	size_t headers_length;
	/* The response's status code (0: none). */
	int status;
	/* A form's POST brought the response. */
	int posted;
	/* The URL of the document the response's request was sent from (NULL: none) and the referrer policy it was sent under. */
	char *referrer;
	int referrer_policy;
	/* The frame's target name (a response). */
	char *name;
	/* What the parent's document decides for the frame's (a response): not a secure context, and its features. */
	int insecure;
	unsigned permissions;
	/* An authenticator's answer (its own copy). */
	struct browser_authenticator_result *answer;
	struct bind_tape tape;
	uint64_t port;
	int64_t seq;
	uint64_t serial;
	uint32_t handle;
	char *origin;
	char *target;
	int source;
	uint64_t source_number;
	int source_via;
	char type[16];
	struct page_pointer pointer;
	char *key;
	char *code;
	/* What a key types (NULL: nothing), the view's own action of it (a VIEW_HISTORY_), and the count of the view's navigations then. */
	char *text;
	int history;
	int64_t navigation;
	int repeat;
	unsigned modifiers;
	/* A wheel's, a key's or a scroll gesture's: whether the iframe's scrolling attribute keeps the frame's document where it is. */
	int still;
	/* The state of the full screen told to a frame that asked (an enum browser_fullscreen). */
	int fullscreen;
	/* The focus, which a response that moves the frame to another agent (moved) gives its document to begin with. */
	int moved;
	int held;
	int focused;
	int enter;
	/* What the keys type in the view's text input, told with the focus (page_text_mode). */
	unsigned text_mode;
	/* An input method's text: what it does (a VIEW_TEXT_), the composing's cursor, what a commit deletes, and the field's session. */
	int op;
	int begin;
	int cursor;
	uint32_t before;
	uint32_t after;
	uint64_t session;
	/* A finger's input: what it did (PAGE_TOUCH_*, VIEW_REMOTE_TAP_*) and the finger's number; or a scroll gesture's step and number. */
	int touch;
	uint32_t contact;
	/* A clipboard read's error and copied forms (REMOTE_ENTRY_CLIPBOARD; clipboard NULL when none). */
	int error;
	struct bind_clipboard_data *clipboard;
	/* Element noted when a press was held behind a waiting paste (NULL: none; freed with remote->own). */
	struct page_press_mark *press_mark;
};

/* What waits for the view's agent. */
enum remote_up_kind {
	REMOTE_UP_MESSAGE,
	REMOTE_UP_NAME,
	REMOTE_UP_NAVIGATE,
	REMOTE_UP_OPEN,
	REMOTE_UP_LOADED,
	REMOTE_UP_PORT,
	REMOTE_UP_JOINT,
	REMOTE_UP_FOCUS,
	REMOTE_UP_LEAVE,
	REMOTE_UP_HISTORY,
	REMOTE_UP_SCROLL,
	REMOTE_UP_GESTURE,
	REMOTE_UP_CLIPBOARD,
	REMOTE_UP_FULLSCREEN,
	REMOTE_UP_MENU,
	REMOTE_UP_FRAGMENT
};

/* What a frame asks of the view's clipboard, or a drag of its selected text (REMOTE_UP_CLIPBOARD). */
enum remote_clipboard_op {
	REMOTE_CLIPBOARD_WRITE,
	REMOTE_CLIPBOARD_READ,
	REMOTE_CLIPBOARD_DRAG
};

/* A step of the program's scroll gesture (REMOTE_ENTRY_SCROLL): its beginning, a move or its end. */
enum remote_scroll_step {
	REMOTE_SCROLL_BEGIN,
	REMOTE_SCROLL_BY,
	REMOTE_SCROLL_END
};

/* What a frame says of the focus (REMOTE_UP_FOCUS): a press in it took the focus, or did not, or its script took it. */
enum remote_focus_op {
	REMOTE_FOCUS_PRESSED,
	REMOTE_FOCUS_DECLINED,
	REMOTE_FOCUS_SCRIPT
};

/*
 * One entry of the queue to the view's agent, of a frame: a message to its
 * parent or its top (target), or to a window of the view's agent that is one
 * of the frames of its parent or its top (target BIND_REMOTE_WINDOW, the
 * window the number of its element; nobody: the sender is no window the
 * receiver can name), a navigation of the frame itself (target
 * BIND_REMOTE_CHILD), of its parent or of its top, or the end of its load;
 * the runner is the thread that delivers it.  A message for a message port
 * at home in a window of the view's agent has no frame (remote is NULL): its
 * tape, the end's number and the message's number.  A step of the page's joint
 * session history goes to the top (target BIND_REMOTE_TOP): its kind of step
 * (a BIND_REMOTE_HISTORY_) and its two numbers.  Five more go to the page's
 * own thread (target BIND_REMOTE_TOP): what the frame says of the focus (op, a
 * REMOTE_FOCUS_), that Tab went past an end of the frame (op: backward),
 * that a key the frame's page left alone asks for an action of the view's (op,
 * a VIEW_HISTORY_), that nothing in the frame could scroll by a wheel or a
 * key (op, a PAGE_SCROLL_; the wheel's distance as the view gave it, delta_x and
 * delta_y), and whether something in it scrolls for the program's scroll gesture
 * (op; the gesture's number, a).  One more asks for the program's menu after a
 * secondary press the frame's page did not cancel (op: the BROWSER_EDIT_*).
 * They say nothing of the key or of what has the focus in the
 * frame, which the parent's page may not know.  cluster is the number of the one
 * whose document said so (one the frame has left is not heard), serial the
 * press answered, and navigation the count of the view's navigations when it
 * got the key.
 */
struct remote_up {
	struct view_remote *remote;
	void *runner;
	int kind;
	int target;
	struct bind_tape tape;
	uint64_t port;
	int64_t seq;
	uint64_t cluster;
	uint64_t serial;
	int64_t navigation;
	char *origin;
	char *target_origin;
	char *url;
	int replace;
	int op;
	double delta_x;
	double delta_y;
	uint32_t a;
	uint32_t b;
	int32_t delta;
	char *referrer;
	int referrer_policy;
	/* The form-action rules a navigation carries (NULL: none). */
	char *rules;
	uint64_t window;
	int nobody;
	char *name;
	char *source;
	char *base;
	char *method;
	char *content_type;
	unsigned char *body;
	size_t body_length;
	unsigned sandbox;
	int noopener;
	int popup;
	unsigned width;
	unsigned height;
	int background;
	/* Clipboard forms for a write queued to the view (NULL: none), and the shared deadline for a read. */
	struct bind_clipboard_data *data;
	int64_t due_us;
};

/*
 * What a frame's window names a frame of its parent's or its top's document by: the number of the frame (the number of
 * the iframe element for a window of the view's agent), the thread that runs a window of the view's agent, and the
 * number of frames that window has.
 */
struct remote_slot {
	uint64_t number;
	void *runner;
	int length;
};

/*
 * The frames of other agents of one page that share an agent: those whose
 * documents have the origin (NULL: an opaque one, which no other frame
 * shares).
 *
 * number (which no other cluster of the view ever has), page, origin,
 * stack_base (the end of its thread's stack) and client never change; page
 * is only compared.  Under the frames' lock: assigned, how many live frames
 * are to be in it (at 0 it takes none any more).  Under its own lock:
 * members (struct view_remote *, each held once: the holder of the view's
 * agent and the threads of the clusters frames leave add them, its own
 * thread takes them out), rung (its thread has work), queued (an entry
 * waits in a member's inbox, or a member ended or moved), closing (its
 * thread ends once it has no member), finished (its thread is over: over is
 * signaled), agent (its heap's, NULL without one, for the question of a page
 * that does not answer), current (the frame whose work runs, NULL between
 * them) and unloading (that work is the end of the frame's page), and what a
 * settle reads: working (a round under way), due_ns (when a member's next
 * timer, image or navigation is due on the monotonic clock, UINT64_MAX:
 * none), requests (its client's requests under way after its last round) and
 * watched (a settle waits for it: its round's end wakes the page's own
 * thread); and frame_waits: an animation frame of a member waits for a
 * present, which wakes the thread.  Its thread's: heap, which its members'
 * pages live in (NULL while none has a page), collect_ns (when a collection
 * for pages that went is due on the monotonic clock, 0: none) and
 * collected_ns (the soonest the next one may be).
 */
struct view_cluster {
	struct view_remotes *remotes;
	uint64_t number;
	const struct page *page;
	char *origin;
	size_t assigned;
	struct wb_thread thread;
	int started;
	const void *stack_base;
	struct net_loader_client *client;
	/* The requests kept alive that its frames' pages left (freed once the client is closed). */
	struct script_left left;
	struct wb_mutex lock;
	struct wb_cond changed;
	struct wb_cond over;
	struct wb_vector members;
	int rung;
	int queued;
	int closing;
	int finished;
	int working;
	int watched;
	int frame_waits;
	uint64_t due_ns;
	size_t requests;
	struct vm_agent *agent;
	struct view_remote *current;
	int unloading;
	struct page_heap *heap;
	uint64_t collect_ns;
	uint64_t collected_ns;
};

/*
 * One frame of another agent.
 *
 * The holder of the view's agent's: element, page (the parent's),
 * runner (the thread of its parent's document), loading (its parent waits
 * for its load).  Under the frames' lock: attached, cluster (the one it is
 * to be in; its own lock is held too when it changes), home (the one whose
 * thread has it), width, height, sized
 * (the size changed since the frame laid out), the scene and its scroll,
 * frames_count, parent_slots, top_slots, parent_number, parent_is_top.  Under its own
 * lock: inbox.  Its home's thread's: own (its page), told
 * (its load was told), epoch_ns, laid (the size it was laid out at),
 * documents (the pages it has shown) and text_done (the last text entry it
 * ran or dropped).  Under the frames' lock too: text (what the view's text
 * input is told of its field).  text_sent is the view's agent's holder's.
 * ending is set under the frames' lock (read through portable_atomic, or plain under that lock).
 * unload_asked is the view's
 * agent's holder's; unload_answered is under its own lock, and answered is
 * broadcast with it when the frame answered a beforeunload.  refs counts the frame's holders
 * (the list, its home, the queue's entries) and is changed atomically.
 */
struct view_remote {
	struct view_remotes *remotes;
	uint64_t number;
	unsigned refs;
	struct view_cluster *cluster;
	struct view_cluster *home;
	struct wb_mutex lock;
	struct wb_vector inbox;
	int ending;
	struct dom_element *element;
	struct page *page;
	void *runner;
	int loading;
	int attached;
	int width;
	int height;
	int sized;
	struct paint_scene *scene;
	uint64_t scene_generation;
	layout_unit scroll_x;
	layout_unit scroll_y;
	int frames_count;
	/*
	 * The frames of its parent's document and its top's, as its window names them (struct remote_slot), the number
	 * its parent's iframe has among its top's (0: its parent is its top), and the documents and their embed generations
	 * the lists were made from (NULL: made again at the next look).  The view's agent's holder makes them.
	 */
	struct wb_vector parent_slots;
	struct wb_vector top_slots;
	uint64_t parent_number;
	const struct dom_document *slots_parent_document;
	const struct dom_document *slots_top_document;
	uint32_t slots_parent_generation;
	uint32_t slots_top_generation;
	int parent_is_top;
	/* The dark color scheme, and the program's window fullscreen, as the page that holds the frame has them (the frames' lock). */
	int dark;
	int window_fullscreen;
	int screen_width;
	int screen_height;
	/* The view is not seen (view_remotes_set_visible; the frames' lock). */
	int hidden;
	/*
	 * Full screen (the holder's): the features the response of the document shown gives it, whether it was told the
	 * window is fullscreen for it, and, under the frames' lock, when the person last pressed or tapped in it or
	 * pressed a key to it that has not been used for a request (monotonic nanoseconds, 0: never).
	 */
	unsigned permissions;
	int fullscreen_held;
	uint64_t press_ns;
	struct page *own;
	int told;
	uint64_t epoch_ns;
	int laid_width;
	int laid_height;
	/* The zoom its parent lays it out under (device pixels for a CSS pixel; the frames' lock), and the zoom and the screen its page was laid out with. */
	float zoom;
	float laid_zoom;
	int laid_screen_width;
	int laid_screen_height;
	/* The frame's thread's: the button of the mouse's last press (-1: none, or a release since) and its place in the frame's viewport. */
	int press_button;
	int press_x;
	int press_y;
	/*
	 * The frame's thread's: the mouse where it last was over the frame (over_inside: it has not left since), the page's
	 * layout and scrolls the frame last looked at, and when what they brought under the mouse is told of it (0: nothing is).
	 */
	struct page_pointer over_pointer;
	int over_inside;
	uint32_t over_layout;
	double over_scroll_y;
	double over_shown_due;
	uint64_t over_due;
	struct wb_cond answered;
	uint64_t unload_asked;
	uint64_t unload_answered;
	/* The embedding page's frame count, shared with the child page. */
	struct bind_frame_tally *tally;
	/*
	 * What of the frame the top-level viewport shows (left, top, right, bottom, in the frame's viewport; seen_any 0:
	 * none of it), as the parent's page last found it, and whether the frame's page has not been told it yet (the
	 * frames' lock).
	 */
	double seen[4];
	int seen_any;
	int seen_changed;
	/* Whether the parent's display list lets a layer below the window show the frame's videos (its item has layer_ok), and whether the frame's page has not been told it yet (the frames' lock). */
	int layers;
	int layers_changed;
	/* The history of the iframe's frame, shared with its element (held, so that the next document is told it). */
	struct bind_session *session;
	/*
	 * The frame's thread's: the count of the view's presents its page last took as a chance for its animation
	 * frames, the count at its last commit (another present since: the drawing is ready for the next), and when an
	 * animation frame that waits while the page has nothing new to draw has its chance instead (0: none).
	 */
	uint64_t presents_seen;
	uint64_t presents_committed;
	uint64_t frame_tick_ns;
	/*
	 * Whether a window of its page has something that hears beforeunload.  Its home's thread writes it under the frames'
	 * lock, before anything of the frame's goes to the view's agent and as each round ends.
	 */
	int hears_unload;
	/* Its home's thread's: its page still needed a layout or a paint after the last try to commit it. */
	int unsettled;
	/* Its home's thread's: an animation frame of its page waited for a present after the last round (its own thread writes it, under no lock). */
	int frame_waits;
	/*
	 * Its home's thread's: whether the frame has the focus of the view's page (its parent's document gave it, or it took it and
	 * told so), and whether the view had its program's then.
	 */
	int held;
	int focused;
	/* What the keys type in the view's text input, as the frame was told last. */
	unsigned text_mode;
	/* The frame's thread's: its last round ran a presented animation frame first (the next runs the timers and images first). */
	int frame_ran;
	/* What the view's text input is told of the frame's focused field (the frames' lock; its text is its own). */
	struct view_text_state text;
	/* The frame's thread's: the pages it has shown, which the text session counts, and the number of the last text entry it ran or dropped. */
	uint32_t documents;
	uint64_t text_done;
	/*
	 * The frame's thread's: the page (its number among documents; 0: none yet) and the document's embed_generation that
	 * frames_count was last counted of, so that the document is walked again only after its iframes may have changed.
	 */
	uint32_t counted_documents;
	uint32_t counted_embeds;
	/* The view's agent's holder's: the number of the last text entry it queued for the frame, and how many documents of another agent the iframe was given. */
	uint64_t text_sent;
	uint32_t moves;
	/* The frame's thread's: pending paste serial (0: none), last issued serial, shared timeout deadline, held input entries, drain guard, timeout-lost flag, dropped press masks, and astray flag. */
	uint64_t paste_serial;
	uint64_t paste_last;
	int64_t paste_due_us;
	struct wb_vector paste_held;
	int paste_draining;
	int paste_lost;
	uint32_t paste_dropped;
	uint32_t paste_tap_dropped;
	int paste_astray;
};

/*
 * A request for an authenticator a frame's window made and the program has not answered: its number, the frame's and
 * the window, which only the frame's thread reads.
 */
struct remote_authentication {
	struct remote_authentication *next;
	uint64_t id;
	uint64_t remote;
	struct bind_window *window;
};

/* A message of a bridge that came ahead of one numbered before it, kept until its turn. */
struct remote_held {
	int64_t seq;
	struct bind_tape tape;
};

/*
 * One bridge between a message port of the view and one of another view's
 * window: its number (opener_bridge's, the same in both views), the end of the
 * view's pair that stands for the other side (at home in no window), and the
 * number of the other window.  next is the number of the message of the end
 * that goes over next; those that came ahead of it wait in held.
 */
struct remote_bridge {
	uint64_t number;
	uint64_t end;
	uint64_t peer;
	int64_t next;
	struct wb_vector held;
};

/* A bridge whose end is to be told to the window of the other view. */
struct remote_ended {
	uint64_t number;
	uint64_t peer;
};

/* The frames of other agents of a view. */
struct view_remotes {
	struct view_frames *frames;
	struct browser_view *view;
	/* Whether the view had a clipboard callback, and one for dragged text, when created (set once in view_remotes_set_view). */
	int has_clipboard;
	int has_drag_text;
	struct wb_mutex lock;
	struct wb_vector live;
	/* The clusters (struct view_cluster *), those that end too until their thread was joined. */
	struct wb_vector clusters;
	/* The number of the next cluster (the holder of the view's agent makes them). */
	uint64_t next_cluster;
	struct wb_vector up;
	uint64_t next_number;
	struct view_ports *ports;
	/* The bridges to other views' message ports (struct remote_bridge; under lock). */
	struct wb_vector bridges;
	/* The registry of locks of the view's instance (locks.c), from view_remotes_set_view on. */
	struct view_locks *locks;
	/* The dedicated workers (worker.c), whose numbers are the frames' too. */
	struct view_workers *workers;
	/* The frames' places are being worked out (view_remotes_seen does not run again inside). */
	int seeing;
	/* How many frames the view's drawing presented (the frames' animation frames wait for them). */
	uint64_t presents;
	/* The screen's size in CSS pixels the program told (0 and 0: not known). */
	int screen_width;
	int screen_height;
	/* The view is not seen (view_remotes_set_visible; under lock). */
	int hidden;
	/* The requests for an authenticator the frames made and the program has not answered (under lock). */
	struct remote_authentication *authentications;
	/* The program's scroll gesture that is a frame's (under lock): the frame (0: none is), its number, and the scroller as the program is given it. */
	uint64_t gesture_frame;
	uint32_t gesture;
	struct browser_scroll_target gesture_target;
	/*
	 * The focus, the holder of the view's agent's: the frame that was told that it has it (0: none), whether the view had its
	 * program's then, what the keys typed in its text input (page_text_mode), and the frame a press went into that has not said yet whether it took the focus (0: none).  The presses
	 * that wait for an answer are numbered (press_serial: the last one's); press_first is the first of those that went into
	 * pressed_frame with none elsewhere since, and press_back says that an earlier one took the focus in vain, which the frame
	 * is told if the last one takes none.  key_owner is the frame the keys go to by all that (0: the page), and
	 * key_since_us when that last changed, on the clock of the program's inputs: what the person typed before was meant for
	 * another document.  Under the lock: focused, the same for the frames' threads.
	 */
	uint64_t focus_frame;
	int focus_window;
	unsigned focus_mode;
	uint64_t pressed_frame;
	uint64_t press_serial;
	uint64_t press_first;
	int press_back;
	uint64_t key_owner;
	int64_t moved_us;
	int focused;
	/*
	 * The text input's, the holder of the view's agent's: the state taken from the frame that the page's focus is on
	 * (view_remotes_text; its text is its own), that frame's number (0: none), and how many times the frame or its
	 * session changed.
	 */
	struct view_text_state shown;
	uint64_t shown_frame;
	uint32_t text_changes;
	/*
	 * Shared user activation timestamps on the monotonic clock, each only moving
	 * forward (0: never, under lock): the latest activation given by a frame of
	 * another agent, and the latest consumption by any window of this view.
	 */
	uint64_t activation_given_ns;
	uint64_t activation_used_ns;
};

static int remote_post(void *context, struct bind_window *from, int kind, uint64_t frame, struct bind_tape *tape, const char *target_origin, const char *origin);
static int remote_navigate(void *context, struct bind_window *from, int kind, uint64_t frame, const char *url, int replace);
static int remote_info(void *context, int kind, uint64_t frame, int what);
static int remote_history(void *context, struct bind_window *from, int op, uint64_t frame, uint32_t a, uint32_t b);
static int remotes_activation(struct view_remotes *remotes, const struct view_remote *giver, int op, uint64_t now, uint64_t *given, uint64_t *used);
static int remote_activation(void *context, int op, uint64_t now, uint64_t *given, uint64_t *used);
static int child_activation(void *context, int op, uint64_t now, uint64_t *given, uint64_t *used);
static uint64_t remote_frame_number(void *context, const struct dom_element *element);
static int child_post(void *context, struct bind_window *from, int kind, uint64_t frame, struct bind_tape *tape, const char *target_origin, const char *origin);
static int child_navigate(void *context, struct bind_window *from, int kind, uint64_t frame, const char *url, int replace);
static int child_open(void *context, struct bind_window *from, const struct bind_open_request *request);
static int child_info(void *context, int kind, uint64_t frame, int what);
static int child_history(void *context, struct bind_window *from, int op, uint64_t frame, uint32_t a, uint32_t b);
static uint64_t child_frame_number(void *context, const struct dom_element *element);
static int child_slot(void *context, int kind, uint64_t frame, size_t index, uint64_t *number);
static uint64_t child_self(void *context, int which);
static struct bind_window *child_local(void *context, uint64_t number);
static int remote_slot_none(void *context, int kind, uint64_t frame, size_t index, uint64_t *number);
static uint64_t remote_self_none(void *context, int which);
static uint64_t remote_element_number(struct view_remotes *remotes, struct dom_element *element);
static void remote_slots_refresh(struct view_remotes *remotes, struct view_remote *remote, int force);
static void remote_slots_update(struct view_remotes *remotes, struct page *page, const struct view_remote *except, int force);
static void remote_slots_stale(struct view_remotes *remotes, struct page *page);
static const struct remote_slot *remote_slot_find(const struct view_remote *remote, uint64_t number, int *via);
static int remote_port_open(void *context, uint64_t reserve, uint64_t *stay, uint64_t *move);
static int remote_port_send(void *context, uint64_t id, struct bind_tape *tape);
static int remote_port_requeue(void *context, uint64_t id, int64_t seq, struct bind_tape *tape);
static int remote_port_move(void *context, uint64_t id, int64_t next);
static int remote_port_claim(void *context, struct bind_window *window, uint64_t id, int64_t *next);
static void remote_port_close(void *context, uint64_t id);
static void remote_port_forget(void *context, struct bind_window *window);
static int remote_locks(void *context, const struct bind_lock_calls **calls, void **calls_context);
static int child_locks(void *context, const struct bind_lock_calls **calls, void **calls_context);
static int lock_call_request(void *context, struct bind_window *window, const struct bind_lock_request *request, uint64_t *serial);
static int lock_call_release(void *context, struct bind_window *window, uint64_t serial);
static int lock_call_abort(void *context, struct bind_window *window, uint64_t serial);
static int lock_call_query(void *context, const struct bind_origin *origin, struct bind_lock_info **list, size_t *count);
static void lock_call_leave(void *context, struct bind_window *window);
static int lock_call_holds(void *context, struct bind_window *window);
static int child_port_open(void *context, uint64_t reserve, uint64_t *stay, uint64_t *move);
static int child_port_send(void *context, uint64_t id, struct bind_tape *tape);
static int child_port_requeue(void *context, uint64_t id, int64_t seq, struct bind_tape *tape);
static int child_port_move(void *context, uint64_t id, int64_t next);
static int child_port_claim(void *context, struct bind_window *window, uint64_t id, int64_t *next);
static void child_port_close(void *context, uint64_t id);
static void child_port_forget(void *context, struct bind_window *window);
static int child_name(void *context, const char *utf8, size_t length);
static int remote_route_view(void *context, void *runner, uint64_t id, int64_t seq, struct bind_tape *tape, int bounded);
static int remote_route_frame(void *context, uint64_t frame, uint64_t id, int64_t seq, struct bind_tape *tape, int bounded);
static void remote_route_cut(void *context, uint64_t id);
static void remote_forget_page(struct view_remote *remote);
static void remote_deliver_port(struct view_remotes *remotes, void *runner, struct remote_up *up);
static struct remote_bridge *remote_bridge_find(struct view_remotes *remotes, uint64_t number, uint64_t end);
static int remote_bridge_add(struct view_remotes *remotes, uint64_t number, uint64_t end, uint64_t peer);
static void remote_bridge_erase(struct view_remotes *remotes, struct remote_bridge *bridge);
static void remote_bridge_drop(struct view_remotes *remotes, uint64_t number);
static int remote_bridge_tape(struct view_remotes *remotes, struct view_openers *openers, uint64_t peer, struct bind_tape *tape, uint64_t **made, size_t *count);
static void remote_bridge_adopt(struct view_remotes *remotes, uint64_t peer, struct bind_tape *tape);
static void remote_bridge_send(struct view_remotes *remotes, struct view_openers *openers, uint64_t number, uint64_t peer, struct bind_tape *tape);
static int remote_bridge_take_held(struct remote_bridge *bridge, int64_t seq, struct bind_tape *tape);
static int remote_bridge_forward(struct view_remotes *remotes, uint64_t end, int64_t seq, struct bind_tape *tape);
static void remote_bridge_receive(struct view_remotes *remotes, uint64_t sender, struct remote_up *up);
static int remote_bridge_waits(struct view_remotes *remotes, const struct remote_bridge *bridge);
static void remote_bridges_ring(struct view_remotes *remotes);
static void remote_round_port(struct view_remote *remote, struct remote_entry *entry);
static struct view_remote *remote_find(struct view_remotes *remotes, uint64_t number);
static int remote_queue(struct view_remote *remote, struct remote_entry *entry, int bounded);
static int remote_make_room(struct view_remote *remote, const struct remote_entry *entry);
static int remote_entry_moves(const struct remote_entry *entry);
static int remote_move_join(struct view_remote *remote, const struct remote_entry *entry);
static int remote_up(struct view_remote *remote, struct remote_up *up);
static void remote_up_free(struct remote_up *up);
static int remote_deliver_open(struct bind_window *window, const struct remote_up *up);
static void remote_deliver_fullscreen(struct view_remotes *remotes, struct view_remote *remote, struct dom_element *element, const struct remote_up *up);
static void remote_fullscreen_state(void *context, struct dom_element *element, int state);
static void remote_fullscreen_send(struct view_remote *remote, int state);
static void remote_script_fullscreen(struct view_remote *remote);
static void remote_fullscreen_left(struct view_remote *remote);
static void remote_fullscreen_up(struct view_remote *remote, int enter, int relayed);
static void remote_drop_tape(struct view_remotes *remotes, const struct bind_tape *tape);
static void remote_up_discard(struct view_remotes *remotes, struct remote_up *up);
static void remote_entry_free(struct remote_entry *entry);
static void remote_entry_discard(struct view_remotes *remotes, struct remote_entry *entry);
static void remote_entry_resend(struct view_remotes *remotes, struct remote_entry *entry);
static int cluster_origin(const char *url, char **origin);
static int cluster_find(struct view_remotes *remotes, struct page *page, char *origin, struct view_cluster **cluster);
static int cluster_create(struct view_remotes *remotes, struct page *page, char *origin, struct view_cluster **cluster);
static int cluster_start(struct view_cluster *cluster);
static int cluster_enter(struct view_cluster *cluster, struct view_remote *remote);
static int cluster_move(struct view_remotes *remotes, struct view_remote *remote, char *origin);
static void cluster_leave(struct view_cluster *cluster);
static void cluster_wake(struct view_cluster *cluster, int queued);
static void cluster_terminate(struct view_cluster *cluster, const struct view_remote *remote, int unloads);
static void cluster_end(struct view_cluster *cluster);
static void cluster_reap(struct view_remotes *remotes);
static void cluster_free(struct view_cluster *cluster);
static void cluster_notify(void *context);
static void cluster_run(void *argument);
static int cluster_wait(struct view_cluster *cluster, uint64_t deadline);
static int cluster_sort_members(struct view_cluster *cluster, size_t *count);
static struct view_remote *cluster_member(struct view_cluster *cluster, size_t index);
static struct view_remote *cluster_turn(struct view_cluster *cluster, size_t index);
static void cluster_set_current(struct view_cluster *cluster, struct view_remote *remote, int unloading);
static void cluster_ring(struct view_cluster *cluster);
static void cluster_note_hears(struct view_cluster *cluster);
static void cluster_settle_owed(struct view_cluster *cluster);
static int cluster_unsettled(const struct view_remote *remote);
static void cluster_advance_time(struct view_cluster *cluster);
static void cluster_dispatch(struct view_cluster *cluster);
static void cluster_publish(struct view_cluster *cluster, uint64_t deadline, int waits);
static int cluster_make_page(struct view_cluster *cluster, struct view_remote *remote, int width, int height, float zoom, int screen_width, int screen_height, struct page **page);
static void cluster_drop_page(struct view_cluster *cluster, struct page *page);
static void cluster_drop_heap(struct view_cluster *cluster);
static void cluster_collect(struct view_cluster *cluster);
static void remote_round_inbox(struct view_remote *remote);
static void remote_fragment_run(struct view_remote *remote, const struct remote_entry *entry);
static void remote_round_page(struct view_remote *remote);
static int remote_stays(struct view_remote *remote);
static void remote_unload(struct view_remote *remote, int gone);
static void remote_leave_page(struct view_remote *remote, int gone);
static void remote_show(struct view_remote *remote, struct remote_entry *entry);
static void remote_input(struct view_remote *remote, struct remote_entry *entry);
static void remote_click(struct view_remote *remote, struct page_pointer *pointer);
static void remote_over_note(struct view_remote *remote);
static void remote_over_settle(struct view_remote *remote);
static void remote_pointer_place(struct page *page, struct page_pointer *pointer);
static void remote_key(struct view_remote *remote, const struct remote_entry *entry);
static void remote_activate(struct view_remote *remote, int space);
static void remote_wheel(struct view_remote *remote, const struct page_pointer *pointer, int still);
static void remote_scroll_unused(struct view_remote *remote, int step, double delta_x, double delta_y);
static int remote_scroll_queue(struct view_remotes *remotes, uint64_t frame, int step, uint32_t gesture, const struct page_pointer *pointer);
static int remote_scroll_join(struct view_remote *remote, const struct remote_entry *entry);
static void remote_gesture(struct view_remote *remote, const struct remote_entry *entry, const struct page_pointer *pointer);
static void remote_gesture_begin(struct view_remote *remote, const struct remote_entry *entry, const struct page_pointer *pointer);
static void remote_gesture_stopped(struct view_remote *remote, uint32_t gesture, double delta_x, double delta_y);
static int remote_gesture_move(struct page *page, double delta_x, double delta_y);
static void remote_target_end(struct browser_scroll_target *target, double delta_x, double delta_y);
static void remote_focus_set(struct view_remote *remote, const struct remote_entry *entry);
static void remote_focus_move(struct view_remote *remote, int backward);
static void remote_focus_take(struct view_remote *remote, int op, uint64_t serial);
static void remote_focus_claim(void *context);
static void remote_focus_decline(struct view_remote *remote, uint64_t serial);
static uint64_t remote_press_begin(const struct view_remotes *remotes, uint64_t frame);
static void remote_press_done(struct view_remotes *remotes, uint64_t frame, uint64_t serial);
static void remote_press_over(struct view_remotes *remotes);
static int remote_focus_tell(struct view_remotes *remotes, uint64_t frame, int held, int focused, int enter, unsigned text_mode);
static void remote_focus_deliver(struct view_remotes *remotes, struct view_remote *remote, int op, uint64_t serial);
static void remote_focus_moved(struct view_remotes *remotes, struct view_remote *remote, struct remote_entry *entry);
static void remote_focus_lost(struct view_remotes *remotes, struct view_remote *remote, struct dom_element *element);
static int remote_say(struct view_remote *remote, int kind, int op, uint64_t serial, int64_t navigation);
static int64_t remote_navigations(const struct view_remotes *remotes);
static void remote_menu(struct view_remote *remote, struct page_pointer *pointer);
static void remote_loaded_check(struct view_remote *remote);
static void remote_script_navigation(struct view_remote *remote);
static void remote_commit(struct view_remote *remote);
static int remote_text_tell(struct view_remote *remote);
static void remote_text(struct view_remote *remote, const struct remote_entry *entry);
static int remote_text_same(const struct view_text_state *one, const struct view_text_state *other);
static void remote_text_copy(struct view_text_state *copy, const struct view_text_state *state);
static uint64_t remote_focused_frame(struct page *page);
static int remote_reframe_scene(struct view_remote *remote, struct paint_scene **made);
static int remote_yield(void *context);
static uint64_t remote_presents(struct view_remote *remote);
static int remote_frames_waiting(struct view_remote *remote);
static void remote_seen_give(struct view_remote *remote, struct page *page, int only_changed);
static void remote_layers_give(struct view_remote *remote, struct page *page, int only_changed);
static uint64_t remote_deadline(struct view_remote *remote);
static double remote_time(const struct view_remote *remote);
static void remote_note_frames(struct view_remote *remote);
static void remote_release(struct view_remote *remote);
static void remote_end(struct view_remote *remote);
static void remote_before_unload_run(struct view_remote *remote, struct vm_agent *agent);
static void remote_unload_answer(struct view_remote *remote, uint64_t serial);
static int remote_navigate_self(struct view_remote *remote, const char *url, int replace, const struct bind_origin *initiator, const char *referrer, int referrer_policy, const char *rules,
    const struct bind_post *post);
static int remote_up_post(struct remote_up *up, const struct bind_post *post);
static int remote_navigate_own(struct view_remote *remote, const char *url);
static char *remote_strdup(const char *text, size_t length);
static int remote_opener_post(struct view_remotes *remotes, struct bind_window *from, uint64_t number, struct bind_tape *tape, const char *target_origin, const char *origin);
static int remote_navigation_fill(struct bind_window *from, const char *url, int replace, struct remote_up *up);
static void remote_opener_free(void *payload);
static int remote_opener_navigate(struct view_remotes *remotes, struct bind_window *from, uint64_t number, const char *url, int replace);
static const char *remote_opener_origin(const struct bind_window *from);
static int remote_opener_arrive(struct page *page, const struct remote_up *up);
static size_t remote_tape_weight(const struct bind_tape *tape);
static int remote_opener_ask(void *context, struct bind_window *from, int op, uint64_t number, struct wb_buffer *text, uint64_t *answer);
static int remote_opener_reserve(void *context, struct bind_window *from, struct bind_open_ticket *ticket);
static void remote_opener_unreserve(void *context, uint64_t number);
static int remote_authenticator_available(void *context);
static int remote_authenticator_start(void *context, struct bind_window *window, struct browser_authenticator_request *request);
static void remote_authenticator_cancel(void *context, struct bind_window *window, uint64_t id);
static struct remote_authentication *remote_authentication_take(struct view_remotes *remotes, uint64_t id);
static void remote_authenticator_deliver(struct view_remote *remote, const struct remote_entry *entry);
static int remote_clipboard_data_copy(const struct bind_clipboard_data *data, struct bind_clipboard_data **copy);
static int remote_up_clipboard_write(struct view_remote *remote, struct remote_up *up);
static void remote_clipboard_key(struct view_remote *remote, const struct remote_entry *entry, int command, uint32_t modifiers);
static int remote_paste_spent(const struct view_remote *remote);
static void remote_paste_wait(struct view_remote *remote, uint64_t serial, int64_t due_us);
static int remote_entry_is_press(const struct remote_entry *entry);
static int remote_paste_holds(const struct remote_entry *entry);
static int remote_paste_push(struct view_remote *remote, struct remote_entry *entry);
static int remote_paste_hold_entry(struct view_remote *remote, struct remote_entry *entry, int *dropped);
static int remote_paste_should_run(struct view_remote *remote, struct remote_entry *held);
static void remote_paste_drop(struct view_remote *remote);
static void remote_paste_discard(struct view_remote *remote);
static void remote_paste_drain(struct view_remote *remote);
static int remote_paste_answer(struct view_remote *remote, struct remote_entry *entry);
static int remote_clipboard_write(void *context, struct page *page, int writer, struct bind_window *window, const struct bind_clipboard_data *data, uint64_t *id);
static int remote_drag_text(void *context, struct page *page, const struct bind_clipboard_data *data);
static void remote_clipboard_forget(void *context, uint64_t id);
static int remote_clipboard_read(void *context, struct page *page, struct bind_window *window, int all, uint64_t *id);
static int remote_clipboard_read_state(void *context, struct page *page);

/* The calls of a frame's page to the program's authenticators (context is the frame). */
static const struct bind_authenticator_calls remote_authenticator_calls = {
	remote_authenticator_available,
	remote_authenticator_start,
	remote_authenticator_cancel
};

/* The calls of a frame's page to the view's clipboard (context is the frame). */
static const struct page_clipboard_host remote_clipboard_host = {
	remote_clipboard_write,
	remote_clipboard_forget,
	remote_clipboard_read,
	remote_clipboard_read_state
};

/* The registry of locks as the windows of a view reach it (context is the view's record of frames). */
static const struct bind_lock_calls remote_lock_calls = {
	lock_call_request,
	lock_call_release,
	lock_call_abort,
	lock_call_query,
	lock_call_leave,
	lock_call_holds
};

/* How the windows of the view's agent reach the frames (an iframe's proxy). */
const struct bind_remote_calls view_remote_parent_calls = {
	remote_post,
	remote_navigate,
	NULL,
	NULL,
	remote_info,
	remote_frame_number,
	remote_port_open,
	remote_port_send,
	remote_port_requeue,
	remote_port_move,
	remote_port_claim,
	remote_port_close,
	remote_port_forget,
	remote_slot_none,
	remote_self_none,
	NULL,
	remote_history,
	remote_locks,
	remote_fullscreen_state,
	remote_activation,
	remote_opener_ask,
	remote_opener_reserve
};

/* How the window of a frame's page reaches its parent and its top. */
static const struct bind_remote_calls remote_child_calls = {
	child_post,
	child_navigate,
	child_name,
	child_open,
	child_info,
	child_frame_number,
	child_port_open,
	child_port_send,
	child_port_requeue,
	child_port_move,
	child_port_claim,
	child_port_close,
	child_port_forget,
	child_slot,
	child_self,
	child_local,
	child_history,
	child_locks,
	remote_fullscreen_state,
	child_activation,
	NULL,
	NULL
};

/* Where the messages of the message ports that cross agents go once their end is at home (ports.h). */
static const struct view_ports_route remote_port_route = {
	remote_route_view,
	remote_route_frame,
	remote_route_cut
};

/* Makes the frames of other agents of a view's frames (none yet). */
int
view_remotes_create(
	struct view_frames *frames,
	struct view_remotes **remotes)
{
	struct view_remotes *made;
	int error;

	/* The record and its lock. */
	*remotes = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->frames = frames;
	made->next_number = 1;
	made->next_cluster = 1;
	wb_vector_init(&made->live, sizeof(struct view_remote *));
	wb_vector_init(&made->clusters, sizeof(struct view_cluster *));
	wb_vector_init(&made->up, sizeof(struct remote_up));
	wb_vector_init(&made->bridges, sizeof(struct remote_bridge));
	error = wb_mutex_init(&made->lock);
	if (error != 0) {
		free(made);
		return error;
	}
	error = view_ports_create(&remote_port_route, made, &made->ports);
	if (error != 0) {
		wb_mutex_destroy(&made->lock);
		free(made);
		return error;
	}
	error = view_workers_create(frames, &made->lock, made->ports, &made->next_number, &made->workers);
	if (error != 0) {
		view_ports_destroy(made->ports);
		wb_mutex_destroy(&made->lock);
		free(made);
		return error;
	}

	/* Succeeded: no frame yet. */
	*remotes = made;
	return 0;
}

/*
 * Tells the frames their view and records whether the view provides a clipboard callback.
 *
 * Capturing the callback's presence once at view creation lets frame threads
 * check it without racing against view teardown clearing view->callbacks.clipboard.
 */
void
view_remotes_set_view(
	struct view_remotes *remotes,
	struct browser_view *view)
{
	const struct browser_callbacks *callbacks;

	/* Records the view and whether the program provided a clipboard callback. */
	remotes->view = view;
	if (view != NULL)
		remotes->locks = view_instance_locks(view);
	remotes->has_clipboard = 0;
	remotes->has_drag_text = 0;
	if (view != NULL) {
		callbacks = view_clipboard_callbacks(view);
		if (callbacks->clipboard != NULL)
			remotes->has_clipboard = 1;
		if (callbacks->drag_text != NULL || callbacks->drag_start != NULL)
			remotes->has_drag_text = 1;
	}

	/* Tells the view's workers their view as well. */
	view_workers_set_view(remotes->workers, view);
}

/* Gives the view's workers. */
struct view_workers *
view_remotes_workers(
	struct view_remotes *remotes)
{
	/* Made with the registry. */
	return remotes->workers;
}

/* Ends whatever frame is left and lets the record go (the view's agent held). */
void
view_remotes_destroy(
	struct view_remotes *remotes)
{
	struct remote_up *up;
	struct remote_bridge *bridge;
	struct remote_held *held;
	size_t index;
	size_t at;

	/* Nothing to let go. */
	if (remotes == NULL)
		return;

	/* A frame still live (none should be) ends, and then the workers. */
	view_remotes_close_all(remotes);
	if (remotes->locks != NULL)
		view_locks_leave_view(remotes->locks, remotes);
	view_workers_destroy(remotes->workers);

	/* The requests nobody answered (their windows went, which ended them). */
	while (remotes->authentications != NULL) {
		struct remote_authentication *left;

		left = remotes->authentications;
		remotes->authentications = left->next;
		free(left);
	}

	/* The queue, the list and the lock. */
	for (index = 0; index < remotes->up.count; index++) {
		up = wb_vector_at(&remotes->up, index);
		remote_up_free(up);
	}

	/* The bridges left, and what they held. */
	for (index = 0; index < remotes->bridges.count; index++) {
		bridge = wb_vector_at(&remotes->bridges, index);
		for (at = 0; at < bridge->held.count; at++) {
			held = wb_vector_at(&bridge->held, at);
			bind_tape_release(&held->tape);
		}
		wb_vector_release(&bridge->held);
	}

	/* Releases the lists, the message ports' registry and the lock. */
	wb_vector_release(&remotes->bridges);
	wb_vector_release(&remotes->up);
	free(remotes->shown.text);
	wb_vector_release(&remotes->live);
	wb_vector_release(&remotes->clusters);
	view_ports_destroy(remotes->ports);
	wb_mutex_destroy(&remotes->lock);
	free(remotes);
}

/* Ends every frame still live, its parent's page gone (none should be left: the pages' iframes ended theirs). */
void
view_remotes_close_all(
	struct view_remotes *remotes)
{
	struct view_remote *remote;
	size_t count;

	/* Each, as a closed one, without its parent's element and page (gone). */
	if (remotes == NULL)
		return;
	count = view_remotes_count(remotes);
	while (count != 0) {
		wb_mutex_lock(&remotes->lock);
		remote = *(struct view_remote **)wb_vector_at(&remotes->live, 0);
		wb_mutex_unlock(&remotes->lock);
		remote->page = NULL;
		remote->element = NULL;
		remote->loading = 0;
		remote_end(remote);

		/* Counts the frames still live. */
		count = view_remotes_count(remotes);
	}

	/* The clusters frames moved away from, whose threads may still end the pages they left. */
	while (remotes->clusters.count != 0)
		cluster_end(*(struct view_cluster **)wb_vector_at(&remotes->clusters, 0));
}

/* Reports how many frames of other agents the view has. */
size_t
view_remotes_count(
	struct view_remotes *remotes)
{
	size_t count;

	/* The list's length, under the lock. */
	if (remotes == NULL)
		return 0;
	wb_mutex_lock(&remotes->lock);

	count = remotes->live.count;

	wb_mutex_unlock(&remotes->lock);
	return count;
}

/* Reports the calls the windows of the view's agent reach the frames through. */
const struct bind_remote_calls *
view_remotes_parent_calls(void)
{
	/* The one table. */
	return &view_remote_parent_calls;
}

/*
 * Shows a response of another origin in an iframe (the view's agent held,
 * on the thread of the iframe's document): in the frame it has, or a new
 * one with its thread, which waits in the view's bound on frames.
 * Reports 0, EAGAIN (no room, or the thread could not start), ENOMEM.
 */
int
view_remotes_load(
	void *context,
	struct page *page,
	struct dom_element *element,
	const struct page_remote_response *response)
{
	struct view_remotes *remotes;
	struct view_remote *remote;
	struct view_cluster *cluster;
	struct remote_entry entry;
	const char *mime;
	char *origin;
	size_t body_size;
	int room;
	int error;

	/* Clusters whose last frame moved away may have ended since. */
	remotes = view_frames_remotes(context);
	cluster_reap(remotes);

	/* The response, copied for the frame's thread. */
	memset(&entry, 0, sizeof(entry));
	entry.kind = REMOTE_ENTRY_LOAD;
	entry.url = remote_strdup(response->url, strlen(response->url));
	mime = "";
	if (response->mime != NULL)
		mime = response->mime;
	entry.mime = remote_strdup(mime, response->mime_length);
	entry.mime_length = response->mime_length;
	if (response->name != NULL)
		entry.name = remote_strdup(response->name, response->name_length);
	body_size = response->length;
	if (body_size == 0)
		body_size = 1U;
	entry.body = malloc(body_size);
	entry.length = response->length;
	entry.ancestor_urls = remote_strdup(response->ancestor_urls != NULL ? response->ancestor_urls : "", response->ancestor_urls != NULL ? response->ancestor_urls_length : 0);
	entry.ancestor_urls_length = response->ancestor_urls != NULL ? response->ancestor_urls_length : 0;
	entry.ancestor_origins = remote_strdup(response->ancestor_origins != NULL ? response->ancestor_origins : "", response->ancestor_origins != NULL ? response->ancestor_origins_length : 0);
	entry.ancestor_origins_length = response->ancestor_origins != NULL ? response->ancestor_origins_length : 0;
	entry.ancestor_list = remote_strdup(response->ancestor_list != NULL ? response->ancestor_list : "", response->ancestor_list != NULL ? response->ancestor_list_length : 0);
	entry.ancestor_list_length = response->ancestor_list != NULL ? response->ancestor_list_length : 0;
	if (response->headers != NULL && response->headers_length != 0) {
		entry.headers = remote_strdup(response->headers, response->headers_length);
		entry.headers_length = response->headers_length;
	}
	if (response->referrer != NULL)
		entry.referrer = remote_strdup(response->referrer, strlen(response->referrer));
	entry.referrer_policy = response->referrer_policy;
	entry.status = response->status;
	entry.posted = response->posted;
	entry.insecure = response->insecure;
	entry.permissions = response->permissions;
	bind_tape_init(&entry.tape);
	if (entry.url == NULL || entry.mime == NULL || entry.body == NULL || entry.ancestor_urls == NULL || entry.ancestor_origins == NULL || entry.ancestor_list == NULL || (response->name != NULL && entry.name == NULL) ||
	    (response->headers != NULL && response->headers_length != 0 && entry.headers == NULL) || (response->referrer != NULL && entry.referrer == NULL)) {
		remote_entry_free(&entry);
		return ENOMEM;
	}

	/* Copies the body. */
	if (response->length != 0)
		memcpy(entry.body, response->body, response->length);

	/* The origin of its document, which its agent is chosen by. */
	error = cluster_origin(response->url, &origin);
	if (error != 0) {
		remote_entry_free(&entry);
		return error;
	}

	/*
	 * The frame the iframe has shows it next (its relatives' frames counted again), in the agent of the response's origin.  A
	 * document of another agent has the focus the last one had, and the keys from now on: those meant for the last one are dropped.
	 */
	remote = element->frame_remote;
	if (remote != NULL) {
		remote_slots_refresh(remotes, remote, 1);
		remote->permissions = response->permissions;
		cluster = remote->cluster;
		error = cluster_move(remotes, remote, origin);
		if (error == 0) {
			entry.cluster = remote->cluster->number;
			if (remote->cluster != cluster)
				remote_focus_moved(remotes, remote, &entry);
			error = remote_queue(remote, &entry, 0);
		}
		if (error != 0) {
			remote_entry_free(&entry);
			return error;
		}
		if (!remote->loading) {
			remote->loading = 1;
			page_remote_loading(remote->page, element);
		}

		/* Succeeded: the frame has the response queued. */
		return 0;
	}

	/* A new frame, in the view's bound (its iframes' threads and its frames). */
	room = view_frames_room(context);
	if (!room || page->loader == NULL) {
		remote_entry_free(&entry);
		free(origin);
		return EAGAIN;
	}

	/* The cluster of its origin. */
	error = cluster_find(remotes, page, origin, &cluster);
	if (error != 0) {
		remote_entry_free(&entry);
		return error;
	}
	entry.cluster = cluster->number;

	/* Allocates the frame. */
	remote = calloc(1, sizeof(*remote));
	if (remote == NULL) {
		remote_entry_free(&entry);
		cluster_leave(cluster);
		return ENOMEM;
	}

	/* Fills the new frame in. */
	remote->remotes = remotes;
	remote->cluster = cluster;
	remote->home = cluster;
	remote->refs = 1U;
	remote->element = element;
	remote->page = page;
	remote->runner = bind_window_runner(element->node.document->view);
	remote->attached = 1;
	remote->parent_is_top = element->node.document->view == page->window;
	remote->dark = page->dark;
	remote->window_fullscreen = page->window_fullscreen;
	remote->permissions = response->permissions;
	remote->tally = page->frame_tally;
	bind_frame_tally_retain(remote->tally);
	wb_vector_init(&remote->inbox, sizeof(struct remote_entry));
	wb_vector_init(&remote->paste_held, sizeof(struct remote_entry));
	wb_vector_init(&remote->parent_slots, sizeof(struct remote_slot));
	wb_vector_init(&remote->top_slots, sizeof(struct remote_slot));

	/* What of it the top-level viewport shows to begin with. */
	page_frame_seen(page, element, remote->seen, &remote->seen_any);
	remote->seen_changed = 1;
	error = wb_mutex_init(&remote->lock);
	if (error == 0)
		error = wb_cond_init(&remote->answered);
	if (error == 0) {
		/* The history of the frame goes on in this agent (the document it takes the history). */
		remote->session = bind_session_share(element);
		if (remote->session == NULL)
			error = ENOMEM;
	}
	if (error == 0)
		error = wb_vector_push(&remote->inbox, &entry);
	if (error != 0) {
		remote_entry_free(&entry);
		remote_release(remote);
		cluster_leave(cluster);
		return error;
	}

	/*
	 * Its number and its place in the list.  The screen and the zoom it begins with are taken under the lock the program's telling
	 * of them writes (the screen as the program last told it, else the parent's; the zoom of the parent's page until its parent's
	 * layout tells the frame's own).
	 */
	wb_mutex_lock(&remotes->lock);

	remote->number = remotes->next_number++;
	remote->hidden = remotes->hidden;
	remote->screen_width = remotes->screen_width;
	remote->screen_height = remotes->screen_height;
	if (remote->screen_width <= 0 || remote->screen_height <= 0) {
		remote->screen_width = page->screen_width;
		remote->screen_height = page->screen_height;
	}
	remote->zoom = page->device_scale > 0.0 ? (float)page->device_scale : 1.0f;
	error = wb_vector_push(&remotes->live, &remote);

	wb_mutex_unlock(&remotes->lock);
	if (error != 0) {
		remote_release(remote);
		cluster_leave(cluster);
		return error;
	}

	/* Its own list of the frames its window names is made before its thread reads it (no relative's names it yet). */
	remote_slots_refresh(remotes, remote, 1);

	/* Its cluster's thread, which shows the response. */
	error = cluster_enter(cluster, remote);
	if (error != 0) {
		wb_mutex_lock(&remotes->lock);
		remotes->live.count--;
		wb_mutex_unlock(&remotes->lock);
		remote_release(remote);
		cluster_leave(cluster);
		if (error != ENOMEM)
			error = EAGAIN;
		return error;
	}

	/* The iframe shows the frame from now: its relatives' lists name it. */
	element->frame_remote = remote;
	element->frame_proxy = NULL;
	remote_slots_update(remotes, page, remote, 1);

	/* Succeeded: the iframe shows the frame; its parent waits for its load. */

	element->frame_listeners = NULL;
	element->frame_listeners_origin = NULL;
	remote->loading = 1;
	page_remote_loading(page, element);
	return 0;
}

/*
 * Ends the frame an iframe shows (the view's agent held): it is taken out
 * of the list, its queue's entries dropped, its task asked to end, its
 * requests woken; the last frame of its cluster is waited for (its page
 * goes with the cluster's thread), another's page goes at its cluster's
 * next round; a load its parent waited for is waited for no more.
 */
void
view_remotes_close(
	void *context,
	struct dom_element *element)
{
	struct view_remotes *remotes;
	struct view_remote *remote;
	struct page *page;

	UNUSED_PARAMETER(context);

	/* The frame, no more the iframe's, then its end (the frames beside it name the iframe by its own number from their next look). */
	remote = element->frame_remote;
	if (remote == NULL)
		return;
	remotes = remote->remotes;
	page = remote->page;
	if (remote->fullscreen_held) {
		remote->fullscreen_held = 0;
		(void)bind_window_fullscreen_frame(element, remote->permissions, 0);
	}
	remote_focus_lost(remotes, remote, element);
	element->frame_remote = NULL;
	element->frame_proxy = NULL;
	remote_end(remote);
	if (page != NULL)
		remote_slots_stale(remotes, page);
}

/*
 * Asks the frame an iframe shows to go to url, a fragment of its document
 * (the view's agent held): queued for the frame's thread, which answers with
 * the element's generation (page_remote_fragment_done).  Returns 0, ENOENT
 * when the iframe shows no frame, ENOBUFS or ENOMEM.
 */
int
view_remotes_fragment(
	void *context,
	struct dom_element *element,
	const char *url,
	int attribute,
	int replace)
{
	struct view_remotes *remotes;
	struct view_remote *remote;
	struct remote_entry entry;
	int error;

	UNUSED_PARAMETER(context);

	/* The frame the iframe shows. */
	remote = element->frame_remote;
	if (remote == NULL)
		return ENOENT;
	remotes = remote->remotes;

	/* The entry, with a copy of the address. */
	memset(&entry, 0, sizeof(entry));
	entry.kind = REMOTE_ENTRY_FRAGMENT;
	entry.serial = element->child_epoch;
	entry.handle = attribute != 0;
	entry.op = replace;
	bind_tape_init(&entry.tape);
	entry.url = strdup(url);
	if (entry.url == NULL)
		return ENOMEM;

	/* Queued for the frame's cluster under the frames' lock. */
	wb_mutex_lock(&remotes->lock);

	entry.cluster = remote->cluster->number;
	error = remote_queue(remote, &entry, 1);

	wb_mutex_unlock(&remotes->lock);
	if (error != 0) {
		remote_entry_discard(remotes, &entry);
		return error;
	}

	/* Succeeded: the frame will answer. */
	return 0;
}

/*
 * A thread that ran windows of the view's agent ends (the view's agent held): no frame's list of its relatives names it
 * as the runner of a window any more, and what waits in the queue for it goes to the page's own thread, which finds no
 * window to give it to.
 */
void
view_remotes_runner_gone(
	struct view_remotes *remotes,
	void *runner)
{
	struct view_remote *remote;
	struct remote_slot *slot;
	struct remote_up *up;
	size_t index;
	size_t at;
	int moved;

	/* Under the lock: the lists and the queue. */
	if (remotes == NULL || runner == NULL)
		return;
	moved = 0;
	wb_mutex_lock(&remotes->lock);

	for (index = 0; index < remotes->live.count; index++) {
		remote = *(struct view_remote **)wb_vector_at(&remotes->live, index);
		for (at = 0; at < remote->parent_slots.count; at++) {
			slot = wb_vector_at(&remote->parent_slots, at);
			if (slot->runner == runner)
				slot->runner = NULL;
		}
		for (at = 0; at < remote->top_slots.count; at++) {
			slot = wb_vector_at(&remote->top_slots, at);
			if (slot->runner == runner)
				slot->runner = NULL;
		}
	}
	for (index = 0; index < remotes->up.count; index++) {
		up = wb_vector_at(&remotes->up, index);
		if (up->runner == runner) {
			up->runner = NULL;
			moved = 1;
		}
	}

	wb_mutex_unlock(&remotes->lock);

	/* The page's thread takes them. */
	if (moved)
		view_frames_ring(remotes->frames, NULL);
}

/*
 * Has the frames some iframes show fire beforeunload, all at once, and
 * waits until each answered, ended, or milliseconds passed (the view's
 * agent held, no lock).  A frame nothing in which hears it is not asked, nor
 * one that already leaves its page for a document in another cluster.
 */
void
view_remotes_before_unload(
	void *context,
	struct dom_element *const *elements,
	size_t count,
	uint32_t milliseconds)
{
	struct view_remotes *remotes;
	struct view_remote **asked;
	uint64_t *serials;
	struct remote_entry entry;
	struct view_remote *remote;
	uint64_t deadline;
	uint64_t now;
	size_t index;
	size_t taken;
	int ending;
	int hears;

	/* What each frame was asked, and its serial. */
	remotes = view_frames_remotes(context);
	asked = calloc(count, sizeof(*asked));
	serials = calloc(count, sizeof(*serials));
	if (asked == NULL || serials == NULL) {
		free(asked);
		free(serials);
		return;
	}

	/* Asks them all before waiting for any. */
	taken = 0;
	for (index = 0; index < count; index++) {
		remote = elements[index]->frame_remote;
		if (remote == NULL)
			continue;

		/* The answer of a frame whose cluster is busy may take all the time there is: only one with something to say is asked. */
		wb_mutex_lock(&remotes->lock);
		hears = remote->hears_unload && remote->home == remote->cluster;
		wb_mutex_unlock(&remotes->lock);
		if (!hears)
			continue;
		memset(&entry, 0, sizeof(entry));
		entry.kind = REMOTE_ENTRY_BEFOREUNLOAD;
		bind_tape_init(&entry.tape);
		entry.serial = ++remote->unload_asked;
		if (remote_queue(remote, &entry, 0) != 0)
			continue;
		asked[taken] = remote;
		serials[taken] = entry.serial;
		taken++;
	}

	/* Waits for each, to one deadline. */
	deadline = wb_os_monotonic_ns() + (uint64_t)milliseconds * 1000000ULL;
	for (index = 0; index < taken; index++) {
		remote = asked[index];
		wb_mutex_lock(&remote->lock);
		for (;;) {
			ending = portable_atomic_load(&remote->ending, PORTABLE_ACQUIRE);
			if (remote->unload_answered >= serials[index] || ending)
				break;
			now = wb_os_monotonic_ns();
			if (now >= deadline)
				break;
			(void)wb_cond_wait_for(&remote->answered, &remote->lock, (uint32_t)((deadline - now + 999999ULL) / 1000000ULL));
		}
		wb_mutex_unlock(&remote->lock);
	}
	free(asked);
	free(serials);
}

/* Ends a frame (the view's agent held; its element's state is the caller's). */
static void
remote_end(
	struct view_remote *remote)
{
	struct view_remotes *remotes;
	struct view_remote **slot;
	struct remote_up *up;
	struct remote_entry *entry;
	struct remote_entry one;
	struct view_cluster *cluster;
	struct view_cluster *home;
	struct wb_vector ported;
	size_t index;
	size_t kept;
	int last;
	int more;
	int single;

	/* Out of the list, its entries out of the queue. */
	remotes = remote->remotes;
	wb_mutex_lock(&remotes->lock);

	remote->attached = 0;
	view_ports_forget_frame(remotes->ports, remote->number);
	remote_bridges_ring(remotes);
	for (index = 0; index < remotes->live.count; index++) {
		slot = wb_vector_at(&remotes->live, index);
		if (*slot != remote)
			continue;
		memmove(slot, slot + 1, (remotes->live.count - index - 1U) * sizeof(*slot));
		remotes->live.count--;
		break;
	}

	/* Drops the entries of the frame that ended. */
	kept = 0;
	for (index = 0; index < remotes->up.count; index++) {
		up = wb_vector_at(&remotes->up, index);
		if (up->remote == remote) {
			view_ports_drop_tape(remotes->ports, &up->tape);
			remote_up_free(up);
			continue;
		}

		/* Moves the entry that stays down to the kept place. */
		*(struct remote_up *)wb_vector_at(&remotes->up, kept) = *up;
		kept++;
	}

	/* Keeps only the entries of other frames. */
	remotes->up.count = kept;

	/*
	 * The messages for message ports that wait in the frame's inbox are sent again, each under its number: an end that
	 * moved on out of the frame gets them at its home now (an end at home here was closed above).  They are taken out
	 * of the inbox under the frame's lock, then sent with the frames' lock alone.  When the table of those taken has no
	 * room, those taken are sent and the inbox looked at again; with no room at all, one at a time.
	 */
	wb_vector_init(&ported, sizeof(struct remote_entry));
	do {
		more = 0;
		single = 0;
		wb_mutex_lock(&remote->lock);

		kept = 0;
		for (index = 0; index < remote->inbox.count; index++) {
			entry = wb_vector_at(&remote->inbox, index);
			if (entry->kind == REMOTE_ENTRY_PORT && !more) {
				if (wb_vector_push(&ported, entry) == 0)
					continue;
				more = 1;
				if (ported.count == 0) {
					one = *entry;
					single = 1;
					continue;
				}
			}
			*(struct remote_entry *)wb_vector_at(&remote->inbox, kept) = *entry;
			kept++;
		}
		remote->inbox.count = kept;

		wb_mutex_unlock(&remote->lock);
		for (index = 0; index < ported.count; index++) {
			entry = wb_vector_at(&ported, index);
			view_ports_resend(remotes->ports, entry->port, entry->seq, &entry->tape);
			remote_entry_free(entry);
		}
		wb_vector_clear(&ported);
		if (single) {
			view_ports_resend(remotes->ports, one.port, one.seq, &one.tape);
			remote_entry_free(&one);
		}
	} while (more);
	wb_vector_release(&ported);

	/* Its end, and its place in its cluster: the last there is the cluster's end (the frame may still be on its way there from its home). */
	portable_atomic_store(&remote->ending, 1, PORTABLE_RELEASE);
	home = remote->home;
	cluster = remote->cluster;
	cluster->assigned--;
	last = cluster->assigned == 0;

	wb_mutex_unlock(&remotes->lock);

	/*
	 * The thread that has it: the frame's own task and the request it waits for end; a task of another frame of the
	 * agent goes on, and the frame's page goes after it.
	 */
	if (home != cluster || !last)
		cluster_terminate(home, remote, 0);
	cluster_wake(home, 1);

	/* The cluster's end waits for its thread, on which the page of a frame it has goes. */
	if (last)
		cluster_end(cluster);

	/* Its load is waited for no more, then the hold on it goes. */
	if (remote->loading && remote->page != NULL)
		(void)page_remote_loaded(remote->page, remote->element, 0);
	remote->loading = 0;
	remote->page = NULL;
	remote->element = NULL;
	remote_release(remote);
	cluster_reap(remotes);
}

/*
 * Gives the number of the frame an iframe shows (0 for none) and the size
 * its parent lays it out at (any of the parent's threads, the style
 * thread's too: the iframe's frame_remote is read only).
 */
uint64_t
view_remotes_frame(
	void *context,
	const struct dom_element *element,
	int width,
	int height,
	float zoom)
{
	struct view_remotes *remotes;
	struct view_remote *remote;
	uint64_t number;
	int changed;

	/* The frame, its size under the lock. */
	remote = element->frame_remote;
	if (remote == NULL)
		return 0;
	remotes = view_frames_remotes(context);
	if (width < 1)
		width = 1;
	if (height < 1)
		height = 1;
	if (!(zoom > 0.0f))
		zoom = 1.0f;
	changed = 0;
	wb_mutex_lock(&remotes->lock);

	number = remote->number;
	if (remote->width != width || remote->height != height || remote->zoom != zoom) {
		remote->width = width;
		remote->height = height;
		remote->zoom = zoom;
		remote->sized = 1;
		changed = 1;
	}

	/* A new size wakes its thread. */
	if (changed)
		cluster_wake(remote->cluster, 0);

	wb_mutex_unlock(&remotes->lock);
	return number;
}

/*
 * Tells the frames the size of the screen in CSS pixels: the ones there are, and the pages they show, take it on their
 * threads.
 */
void
view_remotes_set_screen(
	struct view_remotes *remotes,
	int width,
	int height)
{
	struct view_remote *remote;
	size_t index;

	if (remotes == NULL)
		return;
	wb_mutex_lock(&remotes->lock);
	remotes->screen_width = width;
	remotes->screen_height = height;
	for (index = 0; index < remotes->live.count; index++) {
		remote = *(struct view_remote **)wb_vector_at(&remotes->live, index);
		remote->screen_width = width;
		remote->screen_height = height;
		cluster_wake(remote->cluster, 0);
	}
	wb_mutex_unlock(&remotes->lock);
}

/*
 * Tells the frames whether the view is seen: the ones there are, and the
 * pages they show, take it on their threads, and those made later too.
 */
void
view_remotes_set_visible(
	struct view_remotes *remotes,
	int visible)
{
	struct view_remote *remote;
	size_t index;

	if (remotes == NULL)
		return;
	wb_mutex_lock(&remotes->lock);

	remotes->hidden = !visible;
	for (index = 0; index < remotes->live.count; index++) {
		remote = *(struct view_remote **)wb_vector_at(&remotes->live, index);
		remote->hidden = !visible;
		cluster_wake(remote->cluster, 0);
	}

	wb_mutex_unlock(&remotes->lock);
}

/*
 * Finds again what of each frame of other agents of a page the top-level viewport shows (the page's layout, a scroll
 * or a document changed it), and the page's color scheme and display mode, whose change makes a layout too, and wakes
 * the thread of the ones it changed for.
 */
void
view_remotes_seen(
	void *context,
	struct page *page)
{
	struct view_remotes *remotes;
	struct view_remote *remote;
	double seen[4];
	size_t index;
	int any;

	remotes = view_frames_remotes(context);
	if (remotes == NULL || remotes->seeing)
		return;

	/* The lists of the frames' relatives, made again when a document changed, and the color scheme and the display mode. */
	for (index = 0; index < remotes->live.count; index++) {
		remote = *(struct view_remote **)wb_vector_at(&remotes->live, index);
		if (remote->page != page || remote->element == NULL)
			continue;
		remote_slots_refresh(remotes, remote, 0);
		wb_mutex_lock(&remotes->lock);
		if (remote->dark != page->dark || remote->window_fullscreen != page->window_fullscreen) {
			remote->dark = page->dark;
			remote->window_fullscreen = page->window_fullscreen;
			cluster_wake(remote->cluster, 0);
		}
		wb_mutex_unlock(&remotes->lock);
	}

	/* A layout that is out of date is not done here; the one that follows tells again. */
	if (page_needs_layout(page))
		return;
	remotes->seeing = 1;
	for (index = 0; index < remotes->live.count; index++) {
		remote = *(struct view_remote **)wb_vector_at(&remotes->live, index);
		if (remote->page != page || remote->element == NULL)
			continue;
		page_frame_seen(page, remote->element, seen, &any);
		wb_mutex_lock(&remotes->lock);
		if (any != remote->seen_any || memcmp(seen, remote->seen, sizeof(seen)) != 0) {
			memcpy(remote->seen, seen, sizeof(seen));
			remote->seen_any = any;
			remote->seen_changed = 1;
			cluster_wake(remote->cluster, 0);
		}
		wb_mutex_unlock(&remotes->lock);
	}
	remotes->seeing = 0;
}

/*
 * Finds again whether each frame of other agents of a page has an item in the
 * page's display list that lets a layer below the window show videos (the
 * list has just been made), and wakes the thread of the ones it changed for.
 */
void
view_remotes_layers(
	void *context,
	struct page *page)
{
	struct view_remotes *remotes;
	struct view_remote *remote;
	const struct paint_item *item;
	size_t index;
	size_t other;
	int layers;

	remotes = view_frames_remotes(context);
	if (remotes == NULL || !page->painted)
		return;
	for (index = 0; index < remotes->live.count; index++) {
		remote = *(struct view_remote **)wb_vector_at(&remotes->live, index);
		if (remote->page != page)
			continue;
		/* Every item that draws the frame must allow it (none: no layer). */
		layers = -1;
		for (other = 0; other < page->paint.items.count; other++) {
			item = wb_vector_at(&page->paint.items, other);
			if (item->kind == PAINT_FRAME && item->frame == remote->number && layers != 0)
				layers = item->layer_ok != 0;
		}
		if (layers < 0)
			layers = 0;
		wb_mutex_lock(&remotes->lock);
		if (layers != remote->layers) {
			remote->layers = layers;
			remote->layers_changed = 1;
			cluster_wake(remote->cluster, 0);
		}
		wb_mutex_unlock(&remotes->lock);
	}
}

/* Gives a frame's page whether its videos may be layers (only when it was not given since it changed, if only_changed). */
static void
remote_layers_give(
	struct view_remote *remote,
	struct page *page,
	int only_changed)
{
	int changed;
	int layers;

	wb_mutex_lock(&remote->remotes->lock);
	changed = remote->layers_changed;
	layers = remote->layers;
	remote->layers_changed = 0;
	wb_mutex_unlock(&remote->remotes->lock);
	if (changed || !only_changed)
		page_set_video_layers(page, layers);
}

/* Gives a frame's page what of it the top-level viewport shows (only when it was not given since it changed, if only_changed). */
static void
remote_seen_give(
	struct view_remote *remote,
	struct page *page,
	int only_changed)
{
	double seen[4];
	int any;
	int changed;

	wb_mutex_lock(&remote->remotes->lock);
	changed = remote->seen_changed;
	memcpy(seen, remote->seen, sizeof(seen));
	any = remote->seen_any;
	remote->seen_changed = 0;
	wb_mutex_unlock(&remote->remotes->lock);
	if (changed || !only_changed)
		page_set_frame_seen(page, seen, any);
}

/*
 * Delivers the queue's entries a thread is to deliver (runner: the page's
 * own thread is NULL), each a task of the view's agent: a message to the
 * frame's parent or top, a navigation, the end of a load.
 */
/* The origin a window of another agent that navigates a frame has, from its serialization: a web origin's, else an opaque one. */
static void
remote_initiator(
	const char *text,
	struct bind_origin *origin)
{
	struct net_url url;

	memset(&url, 0, sizeof(url));
	if (text != NULL && strstr(text, "://") != NULL && net_url_parse(text, strlen(text), NULL, &url) == 0 &&
	    bind_origin_of_url(&url, origin) == 0 && origin->kind == BIND_ORIGIN_TUPLE) {
		net_url_release(&url);
		return;
	}
	net_url_release(&url);
	bind_origin_opaque(origin);
}

/*
 * Moves a top-level document to a fragment of itself when that is all a frame of another agent asked its window for
 * (up's URL differs from the document's only from "#" on), as the document's own script would.  Returns 1 when the
 * request is done with, moved or canceled by a listener (*error is 0, ENOMEM or a fatal status), else 0: the URL is
 * to be loaded.
 */
static int
remote_top_fragment(
	struct bind_window *window,
	const struct remote_up *up,
	int *error)
{
	struct wb_buffer now;
	const char *text;
	size_t length;
	size_t wanted;
	int beside;
	int moved;
	int how;

	/* A frame's window is moved by its element's load, and a reload loads. */
	if (window->frame != NULL || window->detached || window->host.location == NULL || up->replace == BIND_NAVIGATION_REVALIDATE)
		return 0;

	/* A URL without a fragment is loaded, the document's own too. */
	wanted = strcspn(up->url, "#");
	if (up->url[wanted] == '\0')
		return 0;

	/* What is before "#" must be the text of the document's URL now, which its scripts may have changed. */
	beside = 0;
	wb_buffer_init(&now);
	*error = window->host.location(window->host.context, BIND_LOCATION_HREF, &now);
	if (*error == 0) {
		text = wb_buffer_string(&now);
		length = strcspn(text, "#");
		beside = length == wanted && memcmp(text, up->url, length) == 0;
	}
	wb_buffer_release(&now);
	if (*error != 0)
		return 1;
	if (!beside)
		return 0;

	/* Goes there: a new entry, unless the frame asked for the entry's place. */
	how = BIND_FRAGMENT_FOREIGN;
	if (up->replace)
		how = BIND_FRAGMENT_REPLACE;
	*error = bind_frame_fragment(window, up->url, how, &moved);

	/* Succeeded: nothing is left to load. */
	return 1;
}

void
view_remotes_deliver(
	struct view_remotes *remotes,
	void *runner)
{
	struct wb_vector taken;
	struct remote_up *up;
	struct bind_post *post;
	struct view_remote *remote;
	struct bind_window *window;
	struct bind_window *found;
	struct bind_origin initiator;
	struct bind_remote_source source;
	struct dom_element *element;
	struct vm_agent *agent;
	struct vm_string *name;
	struct browser_view *view;
	const struct page *left_page;
	size_t index;
	size_t kept;
	uint64_t focused_frame;
	int pushed;
	int delivered;
	int action;
	int left;
	int left_backward;
	int error;

	/* The runner's entries, taken out of the queue. */
	if (remotes == NULL)
		return;
	wb_vector_init(&taken, sizeof(struct remote_up));
	wb_mutex_lock(&remotes->lock);

	kept = 0;
	for (index = 0; index < remotes->up.count; index++) {
		up = wb_vector_at(&remotes->up, index);
		if (up->runner == runner) {
			/* Takes the entry out of the queue, which keeps it when the table of the taken has no room. */
			pushed = wb_vector_push(&taken, up);
			if (pushed == 0)
				continue;
		}

		/* Moves the entry that stays down to the kept place. */
		*(struct remote_up *)wb_vector_at(&remotes->up, kept) = *up;
		kept++;
	}

	/* Keeps the queue's entries that stay. */
	remotes->up.count = kept;

	wb_mutex_unlock(&remotes->lock);

	/* Each, unless its frame ended meanwhile. */
	action = VIEW_HISTORY_NONE;
	left_page = NULL;
	left_backward = 0;
	for (index = 0; index < taken.count; index++) {
		up = wb_vector_at(&taken, index);

		/* A message for a message port has no frame: it goes to the window the end is at home in. */
		if (up->kind == REMOTE_UP_PORT) {
			remote_deliver_port(remotes, runner, up);
			remote_up_free(up);
			continue;
		}
		remote = up->remote;
		element = remote->element;
		if (element == NULL || element->frame_remote != remote || remote->page == NULL) {
			remote_up_discard(remotes, up);
			continue;
		}

		/* Finds the window the entry is for. */
		window = element->node.document->view;
		if (up->target == BIND_REMOTE_TOP)
			window = remote->page->window;
		agent = vm_heap_agent(remote->page->heap);
		vm_agent_task_begin(agent);
		error = 0;
		delivered = 1;

		/* A window of the view's agent that its number names: a frame of the frame's parent's document or of its top's. */
		if (up->target == BIND_REMOTE_WINDOW) {
			window = NULL;
			found = NULL;
			if (element->node.document->view != NULL)
				(void)bind_window_find_number(element->node.document->view, up->window, &found);
			if (found == NULL && remote->page->window != NULL && remote->page->window != element->node.document->view)
				(void)bind_window_find_number(remote->page->window, up->window, &found);
			window = found;
		}
		switch (up->kind) {
		case REMOTE_UP_MESSAGE:
			if (window != NULL) {
				memset(&source, 0, sizeof(source));
				source.kind = BIND_REMOTE_CHILD;
				source.element = element;

				/* A sender that the receiver cannot reach the proxy of (another origin's, or a window inside the frame) is nobody. */
				if (up->target == BIND_REMOTE_WINDOW && (up->nobody || !bind_window_reachable(window, element->node.document->view)))
					source.kind = BIND_REMOTE_NOBODY;
				error = bind_remote_deliver(window, &up->tape, up->origin, up->target_origin, &source);
			} else {
				delivered = 0;
			}

			break;
		case REMOTE_UP_NAME:
			name = vm_string_from_utf8(element->node.document->heap, up->url, strlen(up->url));
			if (name == NULL) {
				error = ENOMEM;
				break;
			}
			element->frame_name = name;
			dom_node_barrier(&element->node, name);
			element->frame_named = 1;
			break;
		case REMOTE_UP_NAVIGATE:
			remote_initiator(up->origin, &initiator);
			post = NULL;
			if (up->method != NULL) {
				post = bind_post_create(up->content_type, up->body, up->body_length);
				if (post == NULL) {
					error = ENOMEM;
					break;
				}
			}
			if (up->target == BIND_REMOTE_CHILD) {
				/* Before the load can start: the document it pages out reads the kind (a reload has handed its own over). */
				bind_session_ask(element, up->replace && up->replace != BIND_NAVIGATION_REVALIDATE);
				error = page_remote_navigate(remote->page, element, &initiator, up->referrer, up->referrer_policy, up->url, up->rules,
				    post, up->replace == BIND_NAVIGATION_REVALIDATE);
			} else if (window != NULL && (post != NULL || !remote_top_fragment(window, up, &error)))
				error = bind_window_request_navigation(window, &initiator, up->referrer, up->referrer_policy, up->url, up->replace, up->rules, post);
			free(post);
			break;
		case REMOTE_UP_JOINT:
			if (up->op == BIND_REMOTE_HISTORY_RECORD)
				error = bind_joint_record_frame(window, element, up->a, up->b);
			else if (up->op == BIND_REMOTE_HISTORY_GO)
				error = bind_joint_go_own(window, up->delta, up->b != 0U);
			break;
		case REMOTE_UP_OPEN:
			if (window != NULL)
				error = remote_deliver_open(window, up);
			break;
		case REMOTE_UP_LOADED:
			if (remote->loading) {
				remote->loading = 0;
				error = page_remote_loaded(remote->page, element, 1);
			}

			break;
		case REMOTE_UP_FRAGMENT:
			error = page_remote_fragment_done(remote->page, element, up->serial, up->op, (int)up->a);
			break;
		case REMOTE_UP_FOCUS:
			/* The answer to a press is the person's doing, and its serial tells whether it is late; a script's claim is its document's. */
			if (up->op != REMOTE_FOCUS_SCRIPT || up->cluster == remote->cluster->number)
				remote_focus_deliver(remotes, remote, up->op, up->serial);
			break;
		case REMOTE_UP_LEAVE:
			if (up->cluster != remote->cluster->number)
				break;

			/* Past an end of the page, the program is told once the entries are done. */
			left = 0;
			error = page_focus_leave_frame(remote->page, element, up->op, &left);
			if (error == 0 && left) {
				left_page = remote->page;
				left_backward = up->op;
			}

			break;
		case REMOTE_UP_HISTORY:
			/* A key from before another navigation, or of a document the frame has left, asks for nothing any more. */
			if (up->cluster == remote->cluster->number && up->navigation == remote_navigations(remotes))
				action = up->op;
			break;
		case REMOTE_UP_SCROLL:
			if (up->cluster == remote->cluster->number)
				view_scroll_around(remotes->view, element, up->op, up->delta_x, up->delta_y);
			break;
		case REMOTE_UP_GESTURE:
			if (up->cluster == remote->cluster->number)
				view_scroll_answered(remotes->view, up->a, up->op);
			break;
		case REMOTE_UP_FULLSCREEN:
			remote_deliver_fullscreen(remotes, remote, element, up);
			break;
		case REMOTE_UP_MENU:
			if (up->cluster == remote->cluster->number)
				view_remote_menu(remotes->view, remote->page, (unsigned)up->op);
			break;
		case REMOTE_UP_CLIPBOARD:
			if (up->cluster != remote->cluster->number)
				break;

			/* Dispatches a frame's clipboard write or focused read request. */
			if (up->op == REMOTE_CLIPBOARD_WRITE && up->data != NULL) {
				error = view_remote_clipboard_write(remotes->view, remote->page, up->data);
			} else if (up->op == REMOTE_CLIPBOARD_DRAG && up->data != NULL) {
				view_remote_drag_text(remotes->view, remote->page, up->data);
			} else if (up->op == REMOTE_CLIPBOARD_READ) {
				focused_frame = remote_focused_frame(remote->page);
				if (focused_frame == remote->number) {
					error = view_remote_clipboard_read(remotes->view,
									   remote->page,
									   remote->number,
									   up->serial,
									   (int)up->a,
									   up->due_us);
				} else {
					(void)view_remotes_clipboard_answer(remotes, remote->number, up->serial, ECANCELED, NULL);
				}
			}
			break;
		default:
			break;
		}

		/* Ends the task the entry ran in. */
		vm_agent_task_end(agent);
		(void)error;

		/* A message nobody read lets go of the ports it carried. */
		if (delivered)
			remote_up_free(up);
		else
			remote_up_discard(remotes, up);
	}

	/* Releases the table of the entries taken. */
	wb_vector_release(&taken);

	/* The program hears that Tab went past an end of the page; what it does may end the frames, so the view is kept here. */
	view = remotes->view;
	if (left_page != NULL)
		view_focus_left(view, left_page, left_backward);

	/* The view's own action of the last key a frame left alone, which may end the page and its frames. */
	if (action != VIEW_HISTORY_NONE)
		view_history_do(view, action);
}

/* Wakes the frames out of their waited requests and asks their tasks to end (the view navigates away or ends). */
void
view_remotes_abort(
	struct view_remotes *remotes)
{
	size_t index;

	/* Each cluster, whichever of its frames runs. */
	if (remotes == NULL)
		return;
	wb_mutex_lock(&remotes->lock);

	for (index = 0; index < remotes->clusters.count; index++)
		cluster_terminate(*(struct view_cluster **)wb_vector_at(&remotes->clusters, index), NULL, 1);

	wb_mutex_unlock(&remotes->lock);
}

/* The latest scene of a frame, held, and its scroll (the drawing's lookup). */
struct paint_scene *
view_remotes_scene(
	void *context,
	uint64_t frame,
	layout_unit *scroll_x,
	layout_unit *scroll_y)
{
	struct view_remotes *remotes;
	struct view_remote *remote;
	struct paint_scene *scene;

	/* The frame's, under the lock. */
	remotes = context;
	scene = NULL;
	if (remotes == NULL)
		return NULL;
	wb_mutex_lock(&remotes->lock);

	remote = remote_find(remotes, frame);
	if (remote != NULL && remote->scene != NULL) {
		scene = remote->scene;
		paint_scene_retain(scene);
		*scroll_x = remote->scroll_x;
		*scroll_y = remote->scroll_y;
	}

	wb_mutex_unlock(&remotes->lock);
	return scene;
}

/* Hands a pointer's input to a frame (the page's own thread). */
int
view_remotes_pointer(
	struct view_remotes *remotes,
	uint64_t frame,
	const char *type,
	const struct page_pointer *pointer)
{
	struct view_remote *remote;
	struct remote_entry entry;
	int joined;
	int press;
	int touches;
	int error;

	/* The entry. */
	memset(&entry, 0, sizeof(entry));
	entry.kind = REMOTE_ENTRY_POINTER;
	snprintf(entry.type, sizeof(entry.type), "%s", type);
	entry.pointer = *pointer;
	bind_tape_init(&entry.tape);

	/* A press, whose answer (whether it took the focus) is waited for. */
	press = strcmp(type, "mousedown") == 0;
	if (press)
		entry.serial = remote_press_begin(remotes, frame);

	/* A press in a frame touches the page shown (before the frames' lock). */
	touches = press && bind_button_touches_history(pointer->button);
	if (touches)
		view_history_touch(remotes->view);

	/* To the frame, if it is there: a move joins the one that waits last. */
	error = ENOENT;
	wb_mutex_lock(&remotes->lock);

	remote = remote_find(remotes, frame);
	if (remote != NULL) {
		if (press)
			remote->press_ns = wb_os_monotonic_ns();
		entry.still = remote->element != NULL && dom_iframe_still(remote->element);
		error = 0;
		joined = remote_move_join(remote, &entry);
		if (!joined)
			error = remote_queue(remote, &entry, 1);
	}

	wb_mutex_unlock(&remotes->lock);
	if (press && error != ENOENT) {
		/* One lost for want of memory is not answered: the keys that follow it are nobody's until the next press, never the page's. */
		remote_press_done(remotes, frame, entry.serial);
	}
	return error;
}

/* Hands an authenticator's answer to the frame whose window asked (the page's own thread). */
int
view_remotes_authenticator_answer(
	struct view_remotes *remotes,
	uint64_t id,
	const struct browser_authenticator_result *result)
{
	struct remote_authentication *asked;
	struct view_remote *remote;
	struct remote_entry entry;
	int error;

	/* The entry, with its own copy of the answer. */
	memset(&entry, 0, sizeof(entry));
	entry.kind = REMOTE_ENTRY_AUTHENTICATOR;
	entry.serial = id;
	bind_tape_init(&entry.tape);
	entry.answer = view_authenticator_result_copy(result);
	if (entry.answer == NULL)
		return ENOMEM;

	/* To the frame, if the request is still waited for. */
	error = ENOENT;
	wb_mutex_lock(&remotes->lock);

	asked = remotes->authentications;
	while (asked != NULL && asked->id != id)
		asked = asked->next;
	remote = NULL;
	if (asked != NULL)
		remote = remote_find(remotes, asked->remote);
	if (remote != NULL)
		error = remote_queue(remote, &entry, 0);

	wb_mutex_unlock(&remotes->lock);
	if (error != 0)
		remote_entry_free(&entry);
	return error;
}

/*
 * Hands a clipboard read's answer to a frame of another agent.
 *
 * Queues a copy of the read's forms (or its error) into the frame's inbox on
 * the page's own thread.  Reports 0, ENOENT when the frame has ended, or ENOMEM.
 */
int
view_remotes_clipboard_answer(
	struct view_remotes *remotes,
	uint64_t frame,
	uint64_t serial,
	int answer_error,
	const struct bind_clipboard_data *data)
{
	struct view_remote *remote;
	struct remote_entry entry;
	int copy_error;
	int queue_error;

	/* Without a remote frames registry, no frame waits for an answer. */
	if (remotes == NULL)
		return ENOENT;

	/* Builds the clipboard answer entry and duplicates any returned forms. */
	memset(&entry, 0, sizeof(entry));
	entry.kind = REMOTE_ENTRY_CLIPBOARD;
	entry.serial = serial;
	entry.error = answer_error;
	bind_tape_init(&entry.tape);
	copy_error = 0;
	if (answer_error == 0 && data != NULL && data->count != 0) {
		copy_error = remote_clipboard_data_copy(data, &entry.clipboard);
		if (copy_error != 0) {
			entry.error = copy_error;
			entry.clipboard = NULL;
		}
	}

	/* Delivers the answer into the frame's inbox unbounded so held inputs unblock. */
	queue_error = ENOENT;
	wb_mutex_lock(&remotes->lock);

	remote = remote_find(remotes, frame);
	if (remote != NULL)
		queue_error = remote_queue(remote, &entry, 0);

	wb_mutex_unlock(&remotes->lock);

	/* Releases the entry when it could not be queued. */
	if (queue_error != 0)
		remote_entry_free(&entry);

	/* Reports a copy failure first, then a queue failure. */
	if (copy_error != 0)
		return copy_error;
	if (queue_error != 0)
		return queue_error;

	/* Succeeded: the frame's inbox holds the clipboard answer. */
	return 0;
}

/* Hands a finger's input to a frame (the page's own thread). */
int
view_remotes_touch(
	struct view_remotes *remotes,
	uint64_t frame,
	int what,
	uint32_t contact,
	const struct page_pointer *pointer)
{
	struct view_remote *remote;
	struct remote_entry entry;
	int press;
	int doing;
	int error;

	/* The entry. */
	memset(&entry, 0, sizeof(entry));
	entry.kind = REMOTE_ENTRY_TOUCH;
	entry.touch = what;
	entry.contact = contact;
	entry.pointer = *pointer;
	bind_tape_init(&entry.tape);

	/* A press, whose answer (whether it took the focus) is waited for. */
	press = what == VIEW_REMOTE_TAP_PRESS;
	if (press)
		entry.serial = remote_press_begin(remotes, frame);

	/* A finger lifted, or a tap's press, is the person's doing; a finger that only went down may still scroll. */
	doing = what == PAGE_TOUCH_UP || what == VIEW_REMOTE_TAP_PRESS;
	if (doing)
		view_history_touch(remotes->view);

	/* To the frame, if it is there. */
	error = ENOENT;
	wb_mutex_lock(&remotes->lock);

	remote = remote_find(remotes, frame);
	if (remote != NULL) {
		if (doing)
			remote->press_ns = wb_os_monotonic_ns();
		error = remote_queue(remote, &entry, 1);
	}

	wb_mutex_unlock(&remotes->lock);
	if (press && error != ENOENT) {
		/* One lost for want of memory is not answered: the keys that follow it are nobody's until the next press, never the page's. */
		remote_press_done(remotes, frame, entry.serial);
	}
	return error;
}

/* Asks a frame whether something at a place in it moves for the program's scroll gesture (the page's own thread). */
int
view_remotes_scroll_ask(
	struct view_remotes *remotes,
	uint64_t frame,
	uint32_t gesture,
	const struct page_pointer *pointer)
{
	int error;

	wb_mutex_lock(&remotes->lock);

	error = remote_scroll_queue(remotes, frame, REMOTE_SCROLL_BEGIN, gesture, pointer);

	wb_mutex_unlock(&remotes->lock);
	return error;
}

/* Makes the program's scroll gesture a frame's, with the scroller as the program is given it (the page's own thread). */
void
view_remotes_scroll_hold(
	struct view_remotes *remotes,
	uint64_t frame,
	uint32_t gesture,
	const struct browser_scroll_target *target)
{
	wb_mutex_lock(&remotes->lock);

	remotes->gesture_frame = frame;
	remotes->gesture = gesture;
	remotes->gesture_target = *target;

	wb_mutex_unlock(&remotes->lock);
}

/* Lets go of what a frame chose for a gesture of the program's, or of the gesture that is a frame's (frame 0), on the page's own thread. */
void
view_remotes_scroll_drop(
	struct view_remotes *remotes,
	uint64_t frame,
	uint32_t gesture)
{
	struct page_pointer pointer;

	/* The frame hears that it is over. */
	memset(&pointer, 0, sizeof(pointer));
	wb_mutex_lock(&remotes->lock);

	if (frame == 0) {
		frame = remotes->gesture_frame;
		gesture = remotes->gesture;
		remotes->gesture_frame = 0;
	}
	if (frame != 0)
		(void)remote_scroll_queue(remotes, frame, REMOTE_SCROLL_END, gesture, &pointer);

	wb_mutex_unlock(&remotes->lock);
}

/* Moves the scroller of the program's scroll gesture that is a frame's, or ends that gesture (any thread): 1, or 0 when the gesture is no frame's. */
int
view_remotes_scroll_step(
	struct view_remotes *remotes,
	uint32_t gesture,
	int end,
	double delta_x,
	double delta_y)
{
	struct browser_scroll_target *target;
	struct page_pointer pointer;
	int error;
	int held;

	/* Under the frames' lock. */
	memset(&pointer, 0, sizeof(pointer));
	pointer.delta_x = delta_x;
	pointer.delta_y = delta_y;
	wb_mutex_lock(&remotes->lock);

	held = remotes->gesture_frame != 0 && remotes->gesture == gesture;
	if (held && end) {
		(void)remote_scroll_queue(remotes, remotes->gesture_frame, REMOTE_SCROLL_END, gesture, &pointer);
		remotes->gesture_frame = 0;
	} else if (held) {
		/* The place the program put it, and a range that goes on again on the sides it leaves. */
		error = remote_scroll_queue(remotes, remotes->gesture_frame, REMOTE_SCROLL_BY, gesture, &pointer);
		target = &remotes->gesture_target;
		target->x += delta_x;
		target->y += delta_y;
		if (delta_x > 0.0)
			target->low_x = -VIEW_REMOTE_SCROLL_RANGE;
		if (delta_x < 0.0)
			target->high_x = VIEW_REMOTE_SCROLL_RANGE;
		if (delta_y > 0.0)
			target->low_y = -VIEW_REMOTE_SCROLL_RANGE;
		if (delta_y < 0.0)
			target->high_y = VIEW_REMOTE_SCROLL_RANGE;

		/* A frame that is gone moves nothing and says nothing: the range ends here. */
		if (error == ENOENT)
			remote_target_end(target, delta_x, delta_y);
	}

	wb_mutex_unlock(&remotes->lock);
	return held;
}

/* Tells the scroller of the program's scroll gesture that is a frame's, as the program is given it (any thread): 1, or 0 when the gesture is no frame's. */
int
view_remotes_scroll_target(
	struct view_remotes *remotes,
	uint32_t gesture,
	struct browser_scroll_target *target)
{
	int held;

	wb_mutex_lock(&remotes->lock);

	held = remotes->gesture_frame != 0 && remotes->gesture == gesture;
	if (held)
		*target = remotes->gesture_target;

	wb_mutex_unlock(&remotes->lock);
	return held;
}

/* Queues a step of the program's scroll gesture for a frame (the frames' lock held): a move joins the one that waits last, and an end is never dropped. */
static int
remote_scroll_queue(
	struct view_remotes *remotes,
	uint64_t frame,
	int step,
	uint32_t gesture,
	const struct page_pointer *pointer)
{
	struct view_remote *remote;
	struct remote_entry entry;
	int joined;
	int error;

	/* The frame, if it is there. */
	remote = remote_find(remotes, frame);
	if (remote == NULL)
		return ENOENT;

	/* The entry; the beginning, on the page's own thread, reads the iframe's scrolling attribute. */
	memset(&entry, 0, sizeof(entry));
	entry.kind = REMOTE_ENTRY_SCROLL;
	entry.touch = step;
	entry.contact = gesture;
	entry.pointer = *pointer;
	bind_tape_init(&entry.tape);
	if (step == REMOTE_SCROLL_BEGIN)
		entry.still = remote->element != NULL && dom_iframe_still(remote->element);

	/* Into its inbox. */
	joined = remote_scroll_join(remote, &entry);
	if (joined)
		return 0;
	error = remote_queue(remote, &entry, step != REMOTE_SCROLL_END);
	return error;
}

/* Adds a move of the program's scroll gesture to the move of it that waits last in the frame's inbox: 1, or 0 when none waits there. */
static int
remote_scroll_join(
	struct view_remote *remote,
	const struct remote_entry *entry)
{
	struct remote_entry *last;
	int joined;

	/* Only a move. */
	if (entry->touch != REMOTE_SCROLL_BY)
		return 0;

	/* The inbox's last entry, under the frame's lock (the frame's thread was woken for it). */
	joined = 0;
	wb_mutex_lock(&remote->lock);

	if (remote->inbox.count > 0) {
		last = wb_vector_at(&remote->inbox, remote->inbox.count - 1U);
		if (last->kind == REMOTE_ENTRY_SCROLL && last->touch == REMOTE_SCROLL_BY && last->contact == entry->contact) {
			last->pointer.delta_x += entry->pointer.delta_x;
			last->pointer.delta_y += entry->pointer.delta_y;
			joined = 1;
		}
	}

	wb_mutex_unlock(&remote->lock);
	return joined;
}

/* Hands a key's input to a frame (the page's own thread). */
int
view_remotes_key(
	struct view_remotes *remotes,
	uint64_t frame,
	const char *type,
	const char *key,
	const char *code,
	const char *text,
	int repeat,
	unsigned modifiers,
	int history)
{
	struct view_remote *remote;
	struct remote_entry entry;
	const char *key_text;
	const char *code_text;
	size_t key_length;
	size_t code_length;
	int touches;
	int error;

	/* The entry. */
	memset(&entry, 0, sizeof(entry));
	entry.kind = REMOTE_ENTRY_KEY;
	snprintf(entry.type, sizeof(entry.type), "%s", type);
	key_text = "";
	key_length = 0;
	if (key != NULL) {
		key_text = key;
		key_length = strlen(key);
	}
	entry.key = remote_strdup(key_text, key_length);
	code_text = "";
	code_length = 0;
	if (code != NULL) {
		code_text = code;
		code_length = strlen(code);
	}
	entry.code = remote_strdup(code_text, code_length);
	if (text != NULL && text[0] != '\0')
		entry.text = remote_strdup(text, strlen(text));
	entry.repeat = repeat;
	entry.modifiers = modifiers;
	entry.history = history;
	entry.navigation = remote_navigations(remotes);
	bind_tape_init(&entry.tape);
	if (entry.key == NULL || entry.code == NULL || (text != NULL && text[0] != '\0' && entry.text == NULL)) {
		remote_entry_free(&entry);
		return ENOMEM;
	}

	/* A key pressed in a frame touches the page shown, but for those bind_key_touches_history leaves out. */
	touches = strcmp(entry.type, "keydown") == 0 && bind_key_touches_history(entry.key, modifiers);
	if (touches)
		view_history_touch(remotes->view);

	/* To the frame, if it is there. */
	error = ENOENT;
	wb_mutex_lock(&remotes->lock);

	remote = remote_find(remotes, frame);
	if (remote != NULL) {
		/* A key pressed to the frame is the person's doing (Escape leaves full screen rather than granting it). */
		if (strcmp(entry.type, "keydown") == 0 && strcmp(entry.key, "Escape") != 0)
			remote->press_ns = wb_os_monotonic_ns();
		entry.still = remote->element != NULL && dom_iframe_still(remote->element);
		error = remote_queue(remote, &entry, 1);
	}

	wb_mutex_unlock(&remotes->lock);
	if (error != 0)
		remote_entry_free(&entry);
	return error;
}

/*
 * How many documents of another agent a frame's iframe was given (the view's
 * agent held), 0 when the frame is gone: a count that differs means the
 * document that was told something then is no longer there.
 */
uint32_t
view_remotes_moves(
	struct view_remotes *remotes,
	uint64_t frame)
{
	struct view_remote *remote;
	uint32_t moves;

	/* The frame's count, while it is there. */
	moves = 0;
	wb_mutex_lock(&remotes->lock);

	remote = remote_find(remotes, frame);
	if (remote != NULL)
		moves = remote->moves;

	wb_mutex_unlock(&remotes->lock);
	return moves;
}

/* Hands an input method's text to a frame (the page's own thread), in the frame's queue with its keys. */
int
view_remotes_send_text(
	struct view_remotes *remotes,
	uint64_t frame,
	int what,
	const char *text,
	int begin,
	int cursor,
	uint32_t before,
	uint32_t after,
	uint64_t session)
{
	struct view_remote *remote;
	struct remote_entry entry;
	const char *sent;
	int error;

	/* The entry, with its own copy of the text. */
	memset(&entry, 0, sizeof(entry));
	entry.kind = REMOTE_ENTRY_TEXT;
	entry.op = what;
	entry.begin = begin;
	entry.cursor = cursor;
	entry.before = before;
	entry.after = after;
	entry.session = session;
	sent = "";
	if (text != NULL)
		sent = text;
	entry.text = remote_strdup(sent, strlen(sent));
	bind_tape_init(&entry.tape);
	if (entry.text == NULL)
		return ENOMEM;

	/* To the frame, if it is there; its number counts once it is queued. */
	error = ENOENT;
	wb_mutex_lock(&remotes->lock);

	remote = remote_find(remotes, frame);
	if (remote != NULL) {
		entry.serial = remote->text_sent + 1U;
		error = remote_queue(remote, &entry, 1);
		if (error == 0)
			remote->text_sent = entry.serial;
	}

	wb_mutex_unlock(&remotes->lock);
	if (error != 0)
		remote_entry_free(&entry);

	/* Reports whether the frame has the text queued. */
	return error;
}

/*
 * Takes the latest state of the field of the frame that shows the page's
 * focused iframe (the view's agent held); another frame or session than the
 * last one counts as a change of the text input's session.
 */
void
view_remotes_text(
	struct view_remotes *remotes,
	struct page *page)
{
	struct view_text_state taken;
	struct view_remote *remote;
	uint64_t frame;

	/* The frame's own state, or none (an empty one). */
	frame = remote_focused_frame(page);
	memset(&taken, 0, sizeof(taken));
	if (frame != 0) {
		wb_mutex_lock(&remotes->lock);

		remote = remote_find(remotes, frame);
		if (remote != NULL)
			remote_text_copy(&taken, &remote->text);

		wb_mutex_unlock(&remotes->lock);
	}

	/* A field of another frame or document: the program's input method starts again. */
	if (frame != remotes->shown_frame || taken.session != remotes->shown.session)
		remotes->text_changes++;

	/* The state taken, in place of the last one. */
	free(remotes->shown.text);
	remotes->shown = taken;
	remotes->shown_frame = frame;
}

/* Reports the state taken last and its frame's number (0: none). */
const struct view_text_state *
view_remotes_shown(
	const struct view_remotes *remotes,
	uint64_t *frame)
{
	/* The one kept. */
	*frame = remotes->shown_frame;
	return &remotes->shown;
}

/* Tells whether the page's focus is on the iframe of the frame the state was taken from. */
int
view_remotes_shown_focused(
	const struct view_remotes *remotes,
	struct page *page)
{
	uint64_t frame;

	/* No state was taken from a frame. */
	if (remotes->shown_frame == 0)
		return 0;

	/* Reports whether the focus is still there. */
	frame = remote_focused_frame(page);
	return frame == remotes->shown_frame;
}

/* Tells whether the frame the state was taken from ran or dropped every text sent to it (the view's agent held). */
int
view_remotes_shown_answered(
	struct view_remotes *remotes)
{
	struct view_remote *remote;
	int answered;

	/* A frame that ended answers for itself. */
	answered = 1;
	wb_mutex_lock(&remotes->lock);

	remote = remote_find(remotes, remotes->shown_frame);
	if (remote != NULL && remotes->shown.done < remote->text_sent)
		answered = 0;

	wb_mutex_unlock(&remotes->lock);
	return answered;
}

/* Reports how many times the frame or the session of the text input's field changed. */
uint32_t
view_remotes_text_changes(
	const struct view_remotes *remotes)
{
	/* The count. */
	return remotes->text_changes;
}

/*
 * Tells the frames which of them has the keys (the view's agent held): the
 * one the page's focused iframe shows, which is also told what they type in
 * the view's text input (text_mode).  The frame that had the focus hears that
 * it lost it before the next one hears that it got it, so that never two have
 * it.  Reports the frame a key goes to now, and notes when that changed.
 */
uint64_t
view_remotes_focus(
	struct view_remotes *remotes,
	struct page *page,
	int window_focused,
	unsigned text_mode)
{
	struct dom_element *element;
	struct view_remote *remote;
	uint64_t frame;
	uint64_t owner;
	int enter;
	int error;

	/* The frame of the page's focused element, if it is an iframe of another agent's, and whether Tab went into it since the last time. */
	frame = 0;
	enter = 0;
	if (page != NULL) {
		element = page_focused_element(page);
		if (element != NULL && element->frame_remote != NULL) {
			remote = element->frame_remote;
			frame = remote->number;
			enter = page->focus_enter;
		}
	}

	/* The view's program's focus, for the frames that take the page's. */
	if (window_focused != remotes->focus_window) {
		wb_mutex_lock(&remotes->lock);
		remotes->focused = window_focused;
		wb_mutex_unlock(&remotes->lock);
	}

	/* The change, told to the one that had it, then to the one that has it; what could not be told is told the next time. */
	error = 0;
	if (frame != remotes->focus_frame && remotes->focus_frame != 0) {
		error = remote_focus_tell(remotes, remotes->focus_frame, 0, 0, 0, text_mode);
		if (error == 0)
			remotes->focus_frame = 0;
	}

	/* Then the one that has it now, when anything it was told changes. */
	if (error == 0 &&
	    frame != 0 &&
	    (frame != remotes->focus_frame ||
	     window_focused != remotes->focus_window ||
	     text_mode != remotes->focus_mode ||
	     enter != 0))
		error = remote_focus_tell(remotes, frame, 1, window_focused, enter, text_mode);
	if (error == 0) {
		remotes->focus_frame = frame;
		remotes->focus_window = window_focused;
		remotes->focus_mode = text_mode;
		if (page != NULL)
			page->focus_enter = 0;
	}

	/* A press's frame has the keys until it said whether it took the focus. */
	owner = frame;
	if (remotes->pressed_frame != 0)
		owner = remotes->pressed_frame;

	/* The frame that has the keys now (remote_focus_moved compares it). */
	remotes->key_owner = owner;
	return owner;
}

/* A press moved the page's focus (the view's agent held): no frame's answer is waited for any more. */
void
view_remotes_page_pressed(
	struct view_remotes *remotes)
{
	/* An answer that comes later is late. */
	remote_press_over(remotes);
}

/*
 * Reports, once, when the frame that has the keys was given another agent's
 * document since the last call (the view's agent held), 0 when it was not.
 */
int64_t
view_remotes_moved(
	struct view_remotes *remotes)
{
	int64_t moved_us;

	/* The time is told once. */
	moved_us = remotes->moved_us;
	remotes->moved_us = 0;
	return moved_us;
}

/* The serial of a press about to go into a frame (the view's agent held), or 0 when the frame has the focus already and no answer is waited for. */
static uint64_t
remote_press_begin(
	const struct view_remotes *remotes,
	uint64_t frame)
{
	if (frame == remotes->focus_frame)
		return 0;
	return remotes->press_serial + 1U;
}

/* A press went into a frame with its serial (the view's agent held): the frame has the keys until it answered. */
static void
remote_press_done(
	struct view_remotes *remotes,
	uint64_t frame,
	uint64_t serial)
{
	/* The frame that has the focus already takes none. */
	if (serial == 0) {
		remote_press_over(remotes);
		return;
	}

	/* The first into the frame since a press elsewhere, or one more. */
	if (remotes->pressed_frame != frame) {
		remote_press_over(remotes);
		remotes->press_first = serial;
	}
	remotes->press_serial = serial;
	remotes->pressed_frame = frame;
}

/* Waits for no frame's answer to a press any more (the view's agent held): a frame that an earlier press gave the focus in vain hears that it lost it. */
static void
remote_press_over(
	struct view_remotes *remotes)
{
	uint64_t frame;
	int back;

	/* The press that was waited for. */
	frame = remotes->pressed_frame;
	back = remotes->press_back;
	remotes->pressed_frame = 0;
	remotes->press_back = 0;

	/* The frame that has the page's focus keeps it. */
	if (back && frame != remotes->focus_frame)
		(void)remote_focus_tell(remotes, frame, 0, 0, 0, remotes->focus_mode);
}

/* Reports the count of the view's navigations, which tells what a frame asks for from what it asked for before another. */
static int64_t
remote_navigations(
	const struct view_remotes *remotes)
{
	/* The view's counter (any thread). */
	return portable_atomic_load(&view_stats_of(remotes->view)->nav_count, PORTABLE_ACQUIRE);
}

/* Queues for a frame whether it has the focus (the view's agent held); one that ended hears nothing.  Reports 0, or ENOMEM. */
static int
remote_focus_tell(
	struct view_remotes *remotes,
	uint64_t frame,
	int held,
	int focused,
	int enter,
	unsigned text_mode)
{
	struct view_remote *remote;
	struct remote_entry entry;
	int error;

	/* The entry. */
	memset(&entry, 0, sizeof(entry));
	entry.kind = REMOTE_ENTRY_FOCUS;
	entry.held = held;
	entry.focused = focused;
	entry.enter = enter;
	entry.text_mode = text_mode;
	bind_tape_init(&entry.tape);

	/* To the frame, if it is there (an entry without memory of its own needs no freeing). */
	error = 0;
	wb_mutex_lock(&remotes->lock);

	remote = remote_find(remotes, frame);
	if (remote != NULL)
		error = remote_queue(remote, &entry, 0);

	wb_mutex_unlock(&remotes->lock);
	return error;
}

/*
 * What a frame said of the focus (a task of the view's agent): a press in it
 * took the focus, or did not, or its script did.  The page's focus goes to the
 * iframe; the frame hears that it has it as the round ends
 * (view_remotes_focus).  A press that the person followed by another
 * elsewhere, or a focus the page did not let go, is told back to the frame,
 * unless a later press in the frame has its answer to come.
 */
static void
remote_focus_deliver(
	struct view_remotes *remotes,
	struct view_remote *remote,
	int op,
	uint64_t serial)
{
	struct dom_element *element;
	int waited;
	int late;

	/* A press that did not take the focus: the frame gives up what a press before the last one elsewhere took. */
	waited = remotes->pressed_frame == remote->number;
	if (op == REMOTE_FOCUS_DECLINED) {
		if (waited && serial == remotes->press_serial)
			remote_press_over(remotes);
		return;
	}

	/* A press that took it: its answer is waited for, or late. */
	late = 0;
	if (op == REMOTE_FOCUS_PRESSED) {
		late = !waited || serial < remotes->press_first;
		if (late && waited) {
			remotes->press_back = 1;
			return;
		}
		if (!late) {
			remotes->pressed_frame = 0;
			remotes->press_back = 0;
		}
	}

	/* The page's focus, unless the person went on elsewhere since the press. */
	element = remote->element;
	if (!late)
		(void)page_focus_frame(remote->page, element);

	/* A listener of the page may have ended the frame, or moved the focus on. */
	if (remote->element == NULL || page_focused_element(remote->page) == element)
		return;
	if (remotes->focus_frame != remote->number)
		(void)remote_focus_tell(remotes, remote->number, 0, 0, 0, remotes->focus_mode);
}

/*
 * A frame is about to be given another agent's document (entry, the view's agent
 * held).  The iframe keeps the focus and the document begins with it: its keys
 * are the document's from now on, never the parent's.  The frame's document may
 * go without the answer to a press the view waits for, so that press is
 * answered here, as one that took the focus.
 */
static void
remote_focus_moved(
	struct view_remotes *remotes,
	struct view_remote *remote,
	struct remote_entry *entry)
{
	struct remote_up up;
	int error;

	/* The state of the old document's field is told of no more (its thread is told not to write it again). */
	wb_mutex_lock(&remotes->lock);

	free(remote->text.text);
	memset(&remote->text, 0, sizeof(remote->text));

	wb_mutex_unlock(&remotes->lock);

	/* The document that heard a key go down is gone, whoever has the keys now (view_remotes_moves). */
	remote->moves++;

	/* The keys are another document's from now on. */
	if (remotes->key_owner == remote->number)
		remotes->moved_us = wb_stats_now_us();

	/* What the frame was told last. */
	entry->moved = 1;
	entry->held = remotes->focus_frame == remote->number;
	entry->focused = remotes->focus_window;
	entry->text_mode = remotes->focus_mode;
	if (remotes->pressed_frame != remote->number)
		return;

	/* The answer, which the page's own thread takes as a task of its own (without memory for it, the frame has the keys until the next press). */
	memset(&up, 0, sizeof(up));
	up.kind = REMOTE_UP_FOCUS;
	up.target = BIND_REMOTE_TOP;
	up.op = REMOTE_FOCUS_PRESSED;
	up.remote = remote;
	up.cluster = remote->cluster->number;
	up.serial = remotes->press_serial;
	bind_tape_init(&up.tape);
	wb_mutex_lock(&remotes->lock);

	portable_atomic_fetch_add(&remote->refs, 1U, PORTABLE_RELAXED);
	error = wb_vector_push(&remotes->up, &up);
	if (error != 0)
		portable_atomic_fetch_sub(&remote->refs, 1U, PORTABLE_RELAXED);
	else
		view_frames_ring(remotes->frames, NULL);

	wb_mutex_unlock(&remotes->lock);
}

/*
 * The iframe is to show no frame of another agent any more: the frame it has
 * loses the focus without a word (the view's agent held).  A press in it that
 * waits for its answer took the person out of the page's field: the page gives
 * up its focus too, or the keys that follow would go back into the field.
 */
static void
remote_focus_lost(
	struct view_remotes *remotes,
	struct view_remote *remote,
	struct dom_element *element)
{
	/* The page's, then the frames' (a frame that ends needs not be told). */
	if (remote->page != NULL)
		page_focus_frame_gone(remote->page, element);
	if (remotes->focus_frame == remote->number)
		remotes->focus_frame = 0;
	if (remotes->pressed_frame == remote->number) {
		remotes->pressed_frame = 0;
		remotes->press_back = 0;
		if (remote->page != NULL)
			page_focus_drop(remote->page);
	}
}

/*
 * Finds the task of the frames that has run longest, for the question of
 * a page that does not answer: 1 with its number and how long it has run
 * in milliseconds, 0 (and both 0) when no frame runs a task.
 */
int
view_remotes_busy(
	struct view_remotes *remotes,
	uint32_t *task,
	uint32_t *milliseconds)
{
	struct view_cluster *cluster;
	uint32_t current;
	uint32_t ran;
	size_t index;
	int busy;

	/* None yet. */
	*task = 0U;
	*milliseconds = 0U;
	if (remotes == NULL)
		return 0;
	wb_mutex_lock(&remotes->lock);

	/* Each cluster's agent, read under the cluster's lock (its thread lets the agent go under it); the longest stays. */
	for (index = 0; index < remotes->clusters.count; index++) {
		cluster = *(struct view_cluster **)wb_vector_at(&remotes->clusters, index);
		wb_mutex_lock(&cluster->lock);

		busy = 0;
		if (cluster->agent != NULL)
			busy = vm_agent_task_since(cluster->agent, &current, &ran);

		wb_mutex_unlock(&cluster->lock);
		if (busy && (*task == 0U || ran > *milliseconds)) {
			*task = current;
			*milliseconds = ran;
		}
	}

	wb_mutex_unlock(&remotes->lock);

	/* Whether a frame runs a task. */
	busy = *task != 0U;
	return busy;
}

/*
 * Counts a present of the view's drawing (on its thread): the animation
 * frames of the frames' pages asked for before it are due, and the frames
 * whose animation frames wait for it wake.
 */
void
view_remotes_presented(
	struct view_remotes *remotes)
{
	struct view_cluster *cluster;
	size_t index;

	/* No frames, no one to tell. */
	if (remotes == NULL)
		return;
	wb_mutex_lock(&remotes->lock);

	/* The count, then each cluster a frame of which waits for it, under its lock. */
	remotes->presents++;
	for (index = 0; index < remotes->clusters.count; index++) {
		cluster = *(struct view_cluster **)wb_vector_at(&remotes->clusters, index);
		wb_mutex_lock(&cluster->lock);

		if (cluster->frame_waits) {
			cluster->rung = 1;
			wb_cond_signal(&cluster->changed);
		}

		wb_mutex_unlock(&cluster->lock);
	}

	wb_mutex_unlock(&remotes->lock);
}

/*
 * Tells, for a settle (the view's agent held), whether a frame has work
 * left by a time on the monotonic clock (by_ns): an entry in its inbox,
 * news, a round under way, a request of its client under way, or a timer,
 * image or navigation due by then; or whether an entry waits in the queue
 * to the view's agent.  A frame found with work wakes the page's own
 * thread when its round ends, for the settle to look again.
 */
int
view_remotes_working(
	struct view_remotes *remotes,
	uint64_t by_ns)
{
	struct view_cluster *cluster;
	struct view_remote *remote;
	size_t index;
	int moving;
	int working;

	/* No frames, nothing under way. */
	if (remotes == NULL)
		return 0;
	wb_mutex_lock(&remotes->lock);

	/* The queue to the view's agent, then a frame on its way to another cluster (the thread that has it wakes the settle). */
	working = remotes->up.count != 0;
	for (index = 0; index < remotes->live.count && !working; index++) {
		remote = *(struct view_remote **)wb_vector_at(&remotes->live, index);
		moving = remote->home != remote->cluster;
		if (!moving)
			continue;
		working = 1;
		wb_mutex_lock(&remote->home->lock);
		remote->home->watched = 1;
		wb_mutex_unlock(&remote->home->lock);
	}

	/* Each cluster that frames are in, under its lock. */
	for (index = 0; index < remotes->clusters.count && !working; index++) {
		cluster = *(struct view_cluster **)wb_vector_at(&remotes->clusters, index);
		if (cluster->assigned == 0)
			continue;
		wb_mutex_lock(&cluster->lock);

		working = cluster->rung || cluster->working || cluster->requests != 0 || cluster->due_ns <= by_ns;
		if (working)
			cluster->watched = 1;

		wb_mutex_unlock(&cluster->lock);
	}

	/* And each worker. */
	if (!working)
		working = view_workers_working(remotes->workers, by_ns);

	wb_mutex_unlock(&remotes->lock);

	/* Whether a frame or a worker has work left by then. */
	return working;
}

/*
 * Asks the frame whose task has a number to end it, and wakes the frame
 * out of the requests it waits for (any thread).  Reports 0, or ESRCH when
 * no frame runs that task (task numbers are the process's, so at most one
 * frame runs it).
 */
int
view_remotes_stop(
	struct view_remotes *remotes,
	uint32_t task)
{
	struct view_cluster *cluster;
	uint32_t current;
	size_t index;
	int error;

	/* No task is none of the frames'. */
	if (remotes == NULL || task == 0U)
		return ESRCH;
	wb_mutex_lock(&remotes->lock);

	/* The cluster that runs the task: its agent asked, its waits woken (the list holds the cluster and its client). */
	error = ESRCH;
	for (index = 0; index < remotes->clusters.count && error != 0; index++) {
		cluster = *(struct view_cluster **)wb_vector_at(&remotes->clusters, index);
		wb_mutex_lock(&cluster->lock);

		current = 0U;
		if (cluster->agent != NULL)
			current = vm_agent_task_current(cluster->agent);
		if (current == task) {
			/* The task, and its waits before another task can begin and wait for a request. */
			vm_agent_request_termination(cluster->agent, task);
			net_loader_client_abort_waited(cluster->client);
			error = 0;
		}

		wb_mutex_unlock(&cluster->lock);
	}

	wb_mutex_unlock(&remotes->lock);
	if (error != 0)
		return error;

	/* Succeeded: the frame's task is asked to end. */
	return 0;
}

/* postMessage of a window of the view's agent to the frame an iframe shows (its proxy's), or to the window of another view. */
static int
remote_post(
	void *context,
	struct bind_window *from,
	int kind,
	uint64_t frame,
	struct bind_tape *tape,
	const char *target_origin,
	const char *origin)
{
	struct view_remotes *remotes;
	struct view_remote *remote;
	struct remote_entry entry;
	const struct remote_slot *slot;
	struct page *page;
	int error;

	/* A window of another view takes it through the instance's registry. */
	remotes = view_frames_remotes(context);
	if (kind == BIND_REMOTE_OPENER) {
		error = remote_opener_post(remotes, from, frame, tape, target_origin, origin);
		return error;
	}

	/* The entry: the tape is the frame's from now on. */
	memset(&entry, 0, sizeof(entry));
	entry.kind = REMOTE_ENTRY_MESSAGE;
	entry.tape = *tape;
	bind_tape_init(tape);
	entry.origin = remote_strdup(origin, strlen(origin));
	entry.target = remote_strdup(target_origin, strlen(target_origin));
	entry.source = BIND_REMOTE_NOBODY;
	if (kind != BIND_REMOTE_CHILD || entry.origin == NULL || entry.target == NULL) {
		remote_entry_discard(remotes, &entry);

		/* A message to anything but a child has no frame; a child's strings that did not copy ran out of memory. */
		if (kind != BIND_REMOTE_CHILD)
			return ENOENT;
		return ENOMEM;
	}

	/* The frame's page's frames, whose lists of the frames they name are made again first if a document changed (their scripts may name one before the next look). */
	wb_mutex_lock(&remotes->lock);

	remote = remote_find(remotes, frame);
	page = remote != NULL ? remote->page : NULL;

	wb_mutex_unlock(&remotes->lock);
	if (remote == NULL) {
		remote_entry_discard(remotes, &entry);
		return ENOENT;
	}
	if (page != NULL)
		remote_slots_update(remotes, page, NULL, 0);
	error = ENOENT;
	wb_mutex_lock(&remotes->lock);

	/* The sender is the frame's parent or its top, or a frame of either that the frame names by a number (anything else: nobody). */
	remote = remote_find(remotes, frame);
	if (remote != NULL) {
		if (remote->element != NULL && from == remote->element->node.document->view) {
			entry.source = BIND_REMOTE_PARENT;
		} else if (remote->page != NULL && from == remote->page->window) {
			entry.source = BIND_REMOTE_TOP;
		} else if (from->frame != NULL && from->frame->frame_number != 0) {
			slot = remote_slot_find(remote, from->frame->frame_number, &entry.source_via);
			if (slot != NULL) {
				entry.source = BIND_REMOTE_WINDOW;
				entry.source_number = slot->number;
			}
		}
		error = remote_queue(remote, &entry, 1);
	}

	wb_mutex_unlock(&remotes->lock);
	if (error != 0)
		remote_entry_discard(remotes, &entry);
	return error;
}

/*
 * A window of the view's agent navigates the frame an iframe shows (its proxy's location): its parent loads the URL into
 * the iframe.  Or it navigates the window of another view.
 */
static int
remote_navigate(
	void *context,
	struct bind_window *from,
	int kind,
	uint64_t frame,
	const char *url,
	int replace)
{
	struct view_remotes *remotes;
	struct view_remote *remote;
	struct dom_element *element;
	struct bind_post *post;
	struct wb_buffer referrer;
	struct page *page;
	char *rules;
	int error;

	/* A window of another view takes it through the instance's registry. */
	remotes = view_frames_remotes(context);
	if (kind == BIND_REMOTE_OPENER) {
		error = remote_opener_navigate(remotes, from, frame, url, replace);
		return error;
	}

	/* The frame (the view's agent is held: its element and page are the caller's to read). */
	if (kind != BIND_REMOTE_CHILD)
		return ENOENT;
	wb_mutex_lock(&remotes->lock);

	remote = remote_find(remotes, frame);
	element = remote != NULL ? remote->element : NULL;
	page = remote != NULL ? remote->page : NULL;

	wb_mutex_unlock(&remotes->lock);
	if (element == NULL || page == NULL)
		return ENOENT;
	/* What a form posts now goes with it; a body that cannot be used navigates nowhere. */
	post = NULL;
	if (from != NULL && !bind_form_post_take(from, url, &post))
		return 0;
	wb_buffer_init(&referrer);
	error = from != NULL ? bind_window_referrer_url(from, &referrer) : 0;

	/* What it carries of the asking document, made before the history is told of anything. */
	rules = NULL;
	if (error == 0 && from != NULL)
		error = bind_navigation_rules(from, url, &rules);

	/* The kind first, before the load can start: the document it pages out reads it. */
	if (error == 0) {
		bind_session_ask(element, replace);
		error = page_remote_navigate(page, element, from != NULL ? bind_window_origin(from) : NULL, referrer.length != 0 ? wb_buffer_string(&referrer) : NULL,
		    from != NULL ? bind_window_referrer_policy(from) : 0, url, rules, post, 0);
	}
	wb_buffer_release(&referrer);
	free(rules);
	free(post);
	return error;
}

/* What a proxy of the view's agent asks of a frame: whether it ended, how many frames its document has. */
static int
remote_info(
	void *context,
	int kind,
	uint64_t frame,
	int what)
{
	struct view_remotes *remotes;
	struct view_remote *remote;
	int value;

	/* Under the lock: a frame gone is closed and has none. */
	remotes = view_frames_remotes(context);
	value = what == BIND_REMOTE_CLOSED ? 1 : 0;
	if (kind != BIND_REMOTE_CHILD)
		return value;
	wb_mutex_lock(&remotes->lock);

	remote = remote_find(remotes, frame);
	if (remote != NULL)
		value = what == BIND_REMOTE_CLOSED ? 0 : remote->frames_count;

	wb_mutex_unlock(&remotes->lock);
	return value;
}

/* A traversal the page's top-level window asks of the frame an iframe shows (a step undone or done again): queued for the frame's thread. */
static int
remote_history(
	void *context,
	struct bind_window *from,
	int op,
	uint64_t frame,
	uint32_t a,
	uint32_t b)
{
	struct view_remotes *remotes;
	struct view_remote *remote;
	struct remote_entry entry;
	int error;

	UNUSED_PARAMETER(from);
	UNUSED_PARAMETER(b);
	if (op != BIND_REMOTE_HISTORY_TRAVERSE)
		return ENOENT;

	/* The entry, for the frame under the frames' lock. */
	remotes = view_frames_remotes(context);
	memset(&entry, 0, sizeof(entry));
	entry.kind = REMOTE_ENTRY_TRAVERSE;
	entry.handle = a;
	bind_tape_init(&entry.tape);
	error = ENOENT;
	wb_mutex_lock(&remotes->lock);

	remote = remote_find(remotes, frame);
	if (remote != NULL)
		error = remote_queue(remote, &entry, 1);

	wb_mutex_unlock(&remotes->lock);
	if (error != 0)
		remote_entry_discard(remotes, &entry);
	return error;
}

/* The number of the frame an iframe of the view's agent shows (0: none). */
static uint64_t
remote_frame_number(
	void *context,
	const struct dom_element *element)
{
	struct view_remote *remote;

	UNUSED_PARAMETER(context);

	/* The frame's number never changes. */
	remote = element->frame_remote;
	if (remote == NULL)
		return 0;
	return remote->number;
}

/*
 * postMessage of a frame's window to a frame of the same relatives (the number of the window of its parent's document
 * or its top's that its window names): another frame of other agents has it in its inbox, a window of the view's agent
 * has it queued for the thread that runs that window.  The sender is the frame's window itself, or, when another window
 * of the frame's page posts, nobody.
 */
static int
child_post_window(
	struct view_remote *remote,
	struct bind_window *from,
	uint64_t frame,
	struct bind_tape *tape,
	const char *target_origin,
	const char *origin)
{
	struct view_remotes *remotes;
	struct view_remote *target;
	struct remote_entry entry;
	struct remote_up up;
	const struct remote_slot *slot;
	int own;
	int error;

	/* The sender is the frame's own window, or nobody the receiver can name; the tape is ours from now on. */
	remotes = remote->remotes;
	own = from != NULL && remote->own != NULL && from == remote->own->window;
	memset(&entry, 0, sizeof(entry));
	entry.kind = REMOTE_ENTRY_MESSAGE;
	entry.tape = *tape;
	bind_tape_init(tape);
	entry.origin = remote_strdup(origin, strlen(origin));
	entry.target = remote_strdup(target_origin, strlen(target_origin));
	entry.source = BIND_REMOTE_NOBODY;
	if (entry.origin == NULL || entry.target == NULL) {
		remote_entry_discard(remotes, &entry);
		return ENOMEM;
	}

	/* A frame of other agents has the message in its inbox (one that is the sender itself is no window to send to). */
	error = ENOENT;
	wb_mutex_lock(&remotes->lock);

	target = remote_find(remotes, frame);
	if (target != NULL && target != remote) {
		if (own) {
			slot = remote_slot_find(target, remote->number, &entry.source_via);
			if (slot != NULL) {
				entry.source = BIND_REMOTE_WINDOW;
				entry.source_number = remote->number;
			}
		}
		error = remote_queue(target, &entry, 1);
	}

	wb_mutex_unlock(&remotes->lock);
	if (target != NULL) {
		if (error != 0)
			remote_entry_discard(remotes, &entry);
		return error;
	}

	/* Else a window of the view's agent, which the thread that runs it delivers to. */
	memset(&up, 0, sizeof(up));
	up.kind = REMOTE_UP_MESSAGE;
	up.target = BIND_REMOTE_WINDOW;
	up.window = frame;
	up.nobody = !own;
	up.tape = entry.tape;
	bind_tape_init(&entry.tape);
	up.origin = entry.origin;
	up.target_origin = entry.target;
	entry.origin = NULL;
	entry.target = NULL;
	remote_entry_free(&entry);
	return remote_up(remote, &up);
}

/* postMessage of a frame's window to its parent or top: queued for the thread that runs that window. */
static int
child_post(
	void *context,
	struct bind_window *from,
	int kind,
	uint64_t frame,
	struct bind_tape *tape,
	const char *target_origin,
	const char *origin)
{
	struct view_remote *remote;
	struct remote_up up;
	int error;

	/* Who hears the message finds the frames the sender's window has now, which its proxies tell. */
	remote = context;
	remote_note_frames(remote);

	/* The entry: the tape is the queue's from now on. */
	if (kind == BIND_REMOTE_WINDOW)
		return child_post_window(remote, from, frame, tape, target_origin, origin);
	if (kind != BIND_REMOTE_PARENT && kind != BIND_REMOTE_TOP)
		return ENOENT;
	memset(&up, 0, sizeof(up));
	up.kind = REMOTE_UP_MESSAGE;
	up.target = kind;
	up.tape = *tape;
	bind_tape_init(tape);
	up.origin = remote_strdup(origin, strlen(origin));
	up.target_origin = remote_strdup(target_origin, strlen(target_origin));
	if (up.origin == NULL || up.target_origin == NULL) {
		remote_drop_tape(remote->remotes, &up.tape);
		bind_tape_release(&up.tape);
		free(up.origin);
		free(up.target_origin);
		return ENOMEM;
	}

	/* Hands the message to the view's queue. */
	error = remote_up(remote, &up);
	if (error != 0)
		return error;

	/* Succeeded: the message is queued for the view. */
	return 0;
}

/* A frame's window navigates its parent or its top (their proxies' location). */
static int
child_navigate(
	void *context,
	struct bind_window *from,
	int kind,
	uint64_t frame,
	const char *url,
	int replace)
{
	struct view_remote *remote;
	struct remote_up up;
	int error;

	UNUSED_PARAMETER(frame);

	/* The entry. */
	remote = context;
	if (kind != BIND_REMOTE_PARENT && kind != BIND_REMOTE_TOP)
		return ENOENT;

	/* What the entry carries of the navigation; a form's body that cannot be used navigates nowhere. */
	error = remote_navigation_fill(from, url, replace, &up);
	if (error == ECANCELED)
		return 0;
	if (error != 0)
		return error;

	/* Hands it to the view's queue. */
	up.target = kind;
	return remote_up(remote, &up);
}

/*
 * Fills an entry with a navigation a window asks another to make to url: the
 * referrer, the initiator's origin, the rules it carries and what a form of
 * the window's posts there (which is taken from it now).  Reports 0,
 * ECANCELED when the form's post cannot go to url (nothing is navigated
 * then), or ENOMEM; the entry holds nothing after either.
 */
static int
remote_navigation_fill(
	struct bind_window *from,
	const char *url,
	int replace,
	struct remote_up *up)
{
	struct bind_post *post;
	struct wb_buffer referrer;
	int taken;
	int ruled;
	int error;

	/* What a form posts now goes with it; a body that cannot be used navigates nowhere. */
	memset(up, 0, sizeof(*up));
	bind_tape_init(&up->tape);
	taken = bind_form_post_take(from, url, &post);
	if (!taken)
		return ECANCELED;

	/* The navigation: where it goes, and who asks. */
	up->kind = REMOTE_UP_NAVIGATE;
	up->replace = replace;
	up->url = remote_strdup(url, strlen(url));
	up->origin = remote_strdup(bind_window_origin(from)->text, strlen(bind_window_origin(from)->text));
	wb_buffer_init(&referrer);
	error = bind_window_referrer_url(from, &referrer);
	up->referrer = error == 0 ? remote_strdup(wb_buffer_string(&referrer), referrer.length) : NULL;
	wb_buffer_release(&referrer);
	up->referrer_policy = from->navigation_referrer_policy != 0 ? from->navigation_referrer_policy : bind_window_referrer_policy(from);

	/* What it carries of the asking document, which the entry holds, and what it posts. */
	ruled = bind_navigation_rules(from, url, &up->rules);
	error = remote_up_post(up, post);
	free(post);
	if (error != 0 || ruled != 0 || up->url == NULL || up->origin == NULL || up->referrer == NULL) {
		remote_up_free(up);
		return ENOMEM;
	}

	/* Succeeded: the entry holds the navigation. */
	return 0;
}

/* A frame's window names itself (window.name): its element keeps the name, which the frame's next documents are given. */
static int
child_name(
	void *context,
	const char *utf8,
	size_t length)
{
	struct view_remote *remote;
	struct remote_up up;

	/* The entry, to the iframe's agent behind the frame's navigations asked later. */
	remote = context;
	memset(&up, 0, sizeof(up));
	up.kind = REMOTE_UP_NAME;
	up.target = BIND_REMOTE_CHILD;
	bind_tape_init(&up.tape);
	up.url = remote_strdup(utf8, length);
	if (up.url == NULL)
		return ENOMEM;
	return remote_up(remote, &up);
}

/*
 * A frame's window asks the program for a new window, through the view's agent that holds its top.  The location of
 * the document that asks, its origin and the sandbox the window is born in are told again from the asking window
 * (from), not taken from what the request says.
 */
static int
child_open(
	void *context,
	struct bind_window *from,
	const struct bind_open_request *request)
{
	struct view_remote *remote;
	struct bind_open_request own;
	struct remote_up up;
	int error;

	/* A page that is not a local file opens no local file, and nor does the document that asks. */
	remote = context;
	if (!page_may_open(remote->own->base, request->url))
		return EACCES;
	memset(&own, 0, sizeof(own));
	error = bind_open_request_fill(from, &own);
	if (error != 0)
		return error;
	if (!page_may_open(own.base, request->url)) {
		free(own.source);
		free(own.base);
		free(own.opener_origin);
		return EACCES;
	}

	/* The entry, which the thread that runs the top's document delivers. */
	memset(&up, 0, sizeof(up));
	up.kind = REMOTE_UP_OPEN;
	up.target = BIND_REMOTE_TOP;
	up.noopener = request->noopener;
	up.popup = request->popup;
	up.background = request->background;
	up.width = request->width;
	up.height = request->height;
	up.sandbox = own.sandbox;
	up.referrer_policy = request->referrer_policy;
	bind_tape_init(&up.tape);
	up.url = remote_strdup(request->url, strlen(request->url));
	up.name = remote_strdup(request->name, strlen(request->name));
	up.source = own.source;
	up.base = own.base;
	up.origin = own.opener_origin;
	if (request->method != NULL) {
		up.method = remote_strdup(request->method, strlen(request->method));
		up.content_type = remote_strdup(request->content_type != NULL ? request->content_type : "", request->content_type != NULL ? strlen(request->content_type) : 0U);
		up.body_length = request->body_length;
		if (request->body_length != 0U) {
			up.body = malloc(request->body_length);
			if (up.body != NULL)
				memcpy(up.body, request->body, request->body_length);
		}
	}
	if (up.url == NULL || up.name == NULL || (request->method != NULL && (up.method == NULL || up.content_type == NULL)) ||
	    (request->body_length != 0U && up.body == NULL)) {
		remote_up_free(&up);
		return ENOMEM;
	}
	return remote_up(remote, &up);
}

/* Copies what a form posts (NULL: nothing) into an entry that navigates.  Returns 0 or ENOMEM. */
static int
remote_up_post(
	struct remote_up *up,
	const struct bind_post *post)
{
	/* A navigation that posts nothing has no method. */
	if (post == NULL)
		return 0;

	/* The method, the type and the body. */
	up->method = remote_strdup("POST", strlen("POST"));
	up->content_type = remote_strdup(post->content_type, strlen(post->content_type));
	up->body_length = post->length;
	if (post->length != 0) {
		up->body = malloc(post->length);
		if (up->body != NULL)
			memcpy(up->body, post->body, post->length);
	}
	if (up->method == NULL || up->content_type == NULL || (post->length != 0 && up->body == NULL))
		return ENOMEM;

	/* Succeeded: the entry posts. */
	return 0;
}

/* Hands the new window a frame asked for to the top-level window it is for (the program takes it from there). */
static int
remote_deliver_open(
	struct bind_window *window,
	const struct remote_up *up)
{
	struct bind_open_request request;

	/* A window leaving, or running its beforeunload listeners, opens nothing: bind_window_request_open refuses it. */
	memset(&request, 0, sizeof(request));
	request.url = up->url;
	request.name = up->name;
	request.source = up->source;
	request.base = up->base;
	request.opener_origin = up->origin;
	request.method = up->method;
	request.content_type = up->content_type;
	request.body = up->body;
	request.body_length = up->body_length;
	request.sandbox = up->sandbox;
	request.noopener = up->noopener;
	request.popup = up->popup;
	request.background = up->background;
	request.width = up->width;
	request.height = up->height;
	request.referrer_policy = up->referrer_policy;
	return bind_window_request_open(window, &request);
}

/*
 * A frame of another agent asked for full screen or left it.  An enter needs
 * the features the response of its document gave it, and the person's recent
 * press or key in it (a request the frame passed on from its own frame was
 * checked where it came from); a refusal is told it.
 */
static void
remote_deliver_fullscreen(
	struct view_remotes *remotes,
	struct view_remote *remote,
	struct dom_element *element,
	const struct remote_up *up)
{
	uint64_t now;
	int pressed;
	int refused;

	/* A leave goes through the documents around the iframe. */
	if (up->op == 0) {
		(void)bind_window_fullscreen_frame(element, remote->permissions, 0);
		return;
	}

	/* The person's doing, used up by this request. */
	pressed = up->b != 0U;
	if (!pressed) {
		now = wb_os_monotonic_ns();
		wb_mutex_lock(&remotes->lock);

		pressed = remote->press_ns != 0U && now - remote->press_ns <= REMOTE_PRESS_LASTS_NS;
		remote->press_ns = 0;

		wb_mutex_unlock(&remotes->lock);
	}

	/* The iframe's part and the documents' around it; the request then waits for the program's answer. */
	refused = !pressed || up->cluster != remote->cluster->number;
	if (!refused)
		refused = bind_window_fullscreen_frame(element, remote->permissions, 1);
	if (refused)
		remote_fullscreen_send(remote, BROWSER_FULLSCREEN_REFUSED);
}

/* A state of the full screen for the frame the iframe element shows (bind_remote_calls, on the thread of its parent's document). */
static void
remote_fullscreen_state(
	void *context,
	struct dom_element *element,
	int state)
{
	struct view_remote *remote;

	UNUSED_PARAMETER(context);
	remote = element->frame_remote;
	if (remote == NULL)
		return;

	/* A frame that was never granted one hears of no window leaving it. */
	if (state == BROWSER_FULLSCREEN_NONE || state == BROWSER_FULLSCREEN_WINDOW) {
		if (!remote->fullscreen_held)
			return;
		remote->fullscreen_held = 0;
	} else if (state == BROWSER_FULLSCREEN_PAGE) {
		remote->fullscreen_held = 1;
	}
	remote_fullscreen_send(remote, state);
}

/* Queues a state of the full screen for a frame; without memory for it the frame's request waits on. */
static void
remote_fullscreen_send(
	struct view_remote *remote,
	int state)
{
	struct view_remotes *remotes;
	struct remote_entry entry;
	int error;

	memset(&entry, 0, sizeof(entry));
	entry.kind = REMOTE_ENTRY_FULLSCREEN;
	entry.fullscreen = state;
	bind_tape_init(&entry.tape);
	remotes = remote->remotes;
	error = ENOENT;
	wb_mutex_lock(&remotes->lock);

	if (remote->attached)
		error = remote_queue(remote, &entry, 0);

	wb_mutex_unlock(&remotes->lock);
	if (error != 0)
		remote_entry_free(&entry);
}

/* Tells the parent's agent that the frame asks to enter full screen or to leave it. */
static void
remote_fullscreen_up(
	struct view_remote *remote,
	int enter,
	int relayed)
{
	struct remote_up up;

	memset(&up, 0, sizeof(up));
	up.kind = REMOTE_UP_FULLSCREEN;
	up.target = BIND_REMOTE_PARENT;
	up.op = enter;
	up.b = relayed != 0;
	up.cluster = remote->home->number;
	bind_tape_init(&up.tape);
	(void)remote_up(remote, &up);
}

/* What the scripts of the frame's page asked of full screen in the round goes to the parent's agent. */
static void
remote_script_fullscreen(
	struct view_remote *remote)
{
	struct vm_agent *agent;
	int pending;
	int enter;
	int taken;

	if (remote->own == NULL || remote->own->window == NULL)
		return;
	pending = bind_window_fullscreen_pending(remote->own->window);
	if (!pending)
		return;

	/* A leave runs the scripts of the documents between, as one task. */
	agent = vm_heap_agent(remote->own->heap);
	vm_agent_task_begin(agent);
	taken = bind_take_fullscreen(remote->own->window, &enter);
	vm_agent_task_end(agent);
	if (taken)
		remote_fullscreen_up(remote, enter, bind_window_fullscreen_relayed(remote->own->window));
}

/* The frame leaves its document: what that held or asked of full screen is given up. */
static void
remote_fullscreen_left(
	struct view_remote *remote)
{
	struct vm_agent *agent;
	int held;

	if (remote->own == NULL || remote->own->window == NULL)
		return;
	agent = vm_heap_agent(remote->own->heap);
	vm_agent_task_begin(agent);
	held = bind_window_fullscreen_left(remote->own->window);
	vm_agent_task_end(agent);
	if (held)
		remote_fullscreen_up(remote, 0, 0);
}

/*
 * What a frame's window asks of its parent or top (never closed while it is shown), their frames' counts, and of a
 * window its number names (a frame of other agents, or a window of the view's agent among the frames of its parent or
 * its top) whether it is gone and how many frames it has.
 */
static int
child_info(
	void *context,
	int kind,
	uint64_t frame,
	int what)
{
	struct view_remote *remote;
	struct view_remote *other;
	const struct remote_slot *slot;
	int value;

	/* Under the lock. */
	remote = context;
	if (kind != BIND_REMOTE_WINDOW && what == BIND_REMOTE_CLOSED)
		return 0;
	wb_mutex_lock(&remote->remotes->lock);

	if (kind == BIND_REMOTE_WINDOW) {
		/* Gone when neither a live frame nor one of the lists has it. */
		other = remote_find(remote->remotes, frame);
		slot = remote_slot_find(remote, frame, NULL);
		if (what == BIND_REMOTE_CLOSED)
			value = other == NULL && slot == NULL ? 1 : 0;
		else
			value = other != NULL ? other->frames_count : (slot != NULL ? slot->length : 0);
	} else {
		value = (int)(kind == BIND_REMOTE_TOP ? remote->top_slots.count : remote->parent_slots.count);
	}

	wb_mutex_unlock(&remote->remotes->lock);
	return value;
}

/* The number of the index-th frame of a frame's parent's document or its top's (the lists' ends: ENOENT). */
static int
child_slot(
	void *context,
	int kind,
	uint64_t frame,
	size_t index,
	uint64_t *number)
{
	struct view_remote *remote;
	const struct wb_vector *slots;
	int error;

	UNUSED_PARAMETER(frame);

	/* Under the lock. */
	remote = context;
	if (kind != BIND_REMOTE_PARENT && kind != BIND_REMOTE_TOP)
		return ENOENT;
	wb_mutex_lock(&remote->remotes->lock);

	slots = kind == BIND_REMOTE_TOP ? &remote->top_slots : &remote->parent_slots;
	error = ENOENT;
	if (index < slots->count) {
		*number = ((const struct remote_slot *)wb_vector_at(slots, index))->number;
		error = 0;
	}

	wb_mutex_unlock(&remote->remotes->lock);
	return error;
}

/* What a frame's window is itself: the frame's number, and the number its parent's iframe has among its top's frames. */
static uint64_t
child_self(
	void *context,
	int which)
{
	struct view_remote *remote;
	uint64_t number;

	/* The frame's number never changes; the parent's is under the lock. */
	remote = context;
	if (which == BIND_REMOTE_SELF_FRAME)
		return remote->number;
	wb_mutex_lock(&remote->remotes->lock);

	number = remote->parent_number;

	wb_mutex_unlock(&remote->remotes->lock);
	return number;
}

/* A window of the view's agent has no frame of the frame's relatives to name by a number (the slots are for the frames' windows). */
static int
remote_slot_none(
	void *context,
	int kind,
	uint64_t frame,
	size_t index,
	uint64_t *number)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(kind);
	UNUSED_PARAMETER(frame);
	UNUSED_PARAMETER(index);
	UNUSED_PARAMETER(number);
	return ENOENT;
}

/* A window of the view's agent is no frame of another agent. */
static uint64_t
remote_self_none(
	void *context,
	int which)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(which);
	return 0;
}

/* The window of another frame of the frame's cluster a number names, or NULL (bind_remote_calls's local; on the cluster's thread, whose the pages are). */
static struct bind_window *
child_local(
	void *context,
	uint64_t number)
{
	struct view_remote *remote;
	struct view_remote *other;
	size_t index;

	/* Each member, by its number, which never changes. */
	remote = context;
	for (index = 0;; index++) {
		other = cluster_member(remote->home, index);
		if (other == NULL)
			break;
		if (other->number == number && other->own != NULL)
			return other->own->window;
	}

	/* Another agent's window's, or a frame's without a document. */
	return NULL;
}

/* A step of the page's joint session history a frame made, or its history.go(): queued for the top-level window of the view's agent. */
static int
child_history(
	void *context,
	struct bind_window *from,
	int op,
	uint64_t frame,
	uint32_t a,
	uint32_t b)
{
	struct view_remote *remote;
	struct remote_up up;

	UNUSED_PARAMETER(from);
	UNUSED_PARAMETER(frame);
	if (op != BIND_REMOTE_HISTORY_RECORD && op != BIND_REMOTE_HISTORY_GO)
		return ENOENT;
	remote = context;
	memset(&up, 0, sizeof(up));
	up.kind = REMOTE_UP_JOINT;
	up.target = BIND_REMOTE_TOP;
	up.op = op;
	up.a = a;
	up.b = b;
	if (op == BIND_REMOTE_HISTORY_GO) {
		/* The step is a signed number carried in the unsigned argument. */
		if (a <= (uint32_t)INT32_MAX)
			up.delta = (int32_t)a;
		else
			up.delta = -(int32_t)(UINT32_MAX - a) - 1;
	}
	bind_tape_init(&up.tape);
	return remote_up(remote, &up);
}

/* A frame's page has no frames of other agents (its iframes keep its agent). */
static uint64_t
child_frame_number(
	void *context,
	const struct dom_element *element)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(element);
	return 0;
}

/*
 * Gives, reads or takes the view's shared user activation across its agents.  A frame that is ending (giver, NULL for
 * the view's own agent) gives and takes none.  USE takes the activation of the time *given, and returns 1 when the view has used
 * up none at that time or later, 0 otherwise; GIVE and READ return 0.
 */
static int
remotes_activation(
	struct view_remotes *remotes,
	const struct view_remote *giver,
	int op,
	uint64_t now,
	uint64_t *given,
	uint64_t *used)
{
	int taken;

	/* Changes or samples the two times as one step among the view's agents. */
	wb_mutex_lock(&remotes->lock);

	taken = 0;
	if (op == BIND_REMOTE_ACTIVATION_GIVE) {
		/* A frame that has ended tells nothing; its page is gone, or going. */
		if (giver == NULL || !giver->ending) {
			if (now > remotes->activation_given_ns)
				remotes->activation_given_ns = now;
		}
	} else if (op == BIND_REMOTE_ACTIVATION_USE) {
		/* Takes the activation unless the view used one up at its time or later; a frame that has ended takes none. */
		if ((giver == NULL || !giver->ending) && *given > remotes->activation_used_ns) {
			taken = 1;
			if (now > remotes->activation_used_ns)
				remotes->activation_used_ns = now;
		}
	} else if (op == BIND_REMOTE_ACTIVATION_READ) {
		/* Copies out what the caller asked for. */
		if (given != NULL)
			*given = remotes->activation_given_ns;
		if (used != NULL)
			*used = remotes->activation_used_ns;
	}

	wb_mutex_unlock(&remotes->lock);

	/* Succeeded: tells whether a USE took the activation. */
	return taken;
}

/* Shares a view's user activation for windows of the view's agent. */
static int
remote_activation(
	void *context,
	int op,
	uint64_t now,
	uint64_t *given,
	uint64_t *used)
{
	struct view_remotes *remotes;
	int taken;

	/* Resolves the view's remote registry from the view_frames context. */
	remotes = view_frames_remotes(context);
	if (remotes == NULL)
		return 0;
	taken = remotes_activation(remotes, NULL, op, now, given, used);

	/* Succeeded: tells whether a USE took the activation. */
	return taken;
}

/* Shares a view's user activation for a frame of another agent. */
static int
child_activation(
	void *context,
	int op,
	uint64_t now,
	uint64_t *given,
	uint64_t *used)
{
	struct view_remote *remote;
	int taken;

	/* Resolves the view's remote registry from the child frame context. */
	remote = context;
	taken = remotes_activation(remote->remotes, remote, op, now, given, used);

	/* Succeeded: tells whether a USE took the activation. */
	return taken;
}

/* Makes a pair of message ports' ends for a window of the view's agent or of a frame (the frames' lock taken here). */
static int
remote_ports_open(
	struct view_remotes *remotes,
	uint64_t reserve,
	uint64_t *stay,
	uint64_t *move)
{
	int status;

	/* The registry, under the lock. */
	wb_mutex_lock(&remotes->lock);

	status = view_ports_open(remotes->ports, reserve, stay, move);

	wb_mutex_unlock(&remotes->lock);
	return status;
}

/* Sends a message from a message port's end (the frames' lock taken here). */
static int
remote_ports_send(
	struct view_remotes *remotes,
	uint64_t id,
	struct bind_tape *tape)
{
	int status;

	/* The registry, under the lock. */
	wb_mutex_lock(&remotes->lock);

	status = view_ports_send(remotes->ports, id, tape);

	wb_mutex_unlock(&remotes->lock);
	return status;
}

/* Sends a message again to a message port's end under its number (the frames' lock taken here). */
static int
remote_ports_requeue(
	struct view_remotes *remotes,
	uint64_t id,
	int64_t seq,
	struct bind_tape *tape)
{
	int status;

	/* The registry, under the lock. */
	wb_mutex_lock(&remotes->lock);

	status = view_ports_requeue(remotes->ports, id, seq, tape);

	wb_mutex_unlock(&remotes->lock);
	return status;
}

/* Takes a message port's end out of its home (the frames' lock taken here). */
static int
remote_ports_move(
	struct view_remotes *remotes,
	uint64_t id,
	int64_t next)
{
	int status;

	/* The registry, under the lock. */
	wb_mutex_lock(&remotes->lock);

	status = view_ports_move(remotes->ports, id, next);

	wb_mutex_unlock(&remotes->lock);
	return status;
}

/* Makes a window the home of a message port's end (the frames' lock taken here). */
static int
remote_ports_claim(
	struct view_remotes *remotes,
	uint64_t id,
	struct bind_window *window,
	uint64_t frame,
	void *runner,
	int64_t *next)
{
	int status;

	/* The registry, under the lock. */
	wb_mutex_lock(&remotes->lock);

	status = view_ports_claim(remotes->ports, id, window, frame, runner, next);

	wb_mutex_unlock(&remotes->lock);
	return status;
}

/* Closes a message port's end (the frames' lock taken here). */
static void
remote_ports_close(
	struct view_remotes *remotes,
	uint64_t id)
{
	/* The registry, under the lock. */
	wb_mutex_lock(&remotes->lock);

	view_ports_close(remotes->ports, id);
	remote_bridges_ring(remotes);

	wb_mutex_unlock(&remotes->lock);
}

/* Closes the message ports' ends at home in a window (the frames' lock taken here). */
static void
remote_ports_forget(
	struct view_remotes *remotes,
	struct bind_window *window)
{
	/* The registry, under the lock. */
	wb_mutex_lock(&remotes->lock);

	view_ports_forget_window(remotes->ports, window);
	remote_bridges_ring(remotes);

	wb_mutex_unlock(&remotes->lock);
}

/* The calls of the windows of the view's agent for message ports: their frames' number is 0, their thread the window's runner. */
static int
remote_port_open(
	void *context,
	uint64_t reserve,
	uint64_t *stay,
	uint64_t *move)
{
	/* The view's registry. */
	return remote_ports_open(view_frames_remotes(context), reserve, stay, move);
}

static int
remote_port_send(
	void *context,
	uint64_t id,
	struct bind_tape *tape)
{
	struct view_remotes *remotes;
	struct view_remote *remote;
	size_t index;

	/* The frames' lists are made again if a document changed (the message may reach a frame that names a window by them), then the view's registry. */
	remotes = view_frames_remotes(context);
	for (index = 0; index < remotes->live.count; index++) {
		remote = *(struct view_remote **)wb_vector_at(&remotes->live, index);
		remote_slots_refresh(remotes, remote, 0);
	}
	return remote_ports_send(remotes, id, tape);
}

static int
remote_port_requeue(
	void *context,
	uint64_t id,
	int64_t seq,
	struct bind_tape *tape)
{
	/* The view's registry. */
	return remote_ports_requeue(view_frames_remotes(context), id, seq, tape);
}

static int
remote_port_move(
	void *context,
	uint64_t id,
	int64_t next)
{
	/* The view's registry. */
	return remote_ports_move(view_frames_remotes(context), id, next);
}

static int
remote_port_claim(
	void *context,
	struct bind_window *window,
	uint64_t id,
	int64_t *next)
{
	/* At home in the view's agent, on the thread that runs the window. */
	return remote_ports_claim(view_frames_remotes(context), id, window, 0, bind_window_runner(window), next);
}

static void
remote_port_close(
	void *context,
	uint64_t id)
{
	/* The view's registry. */
	remote_ports_close(view_frames_remotes(context), id);
}

static void
remote_port_forget(
	void *context,
	struct bind_window *window)
{
	/* The view's registry. */
	remote_ports_forget(view_frames_remotes(context), window);
}

/* The calls of the windows of a frame of another agent for message ports: their frame's number, no runner (the frame's thread runs them). */
static int
child_port_open(
	void *context,
	uint64_t reserve,
	uint64_t *stay,
	uint64_t *move)
{
	struct view_remote *remote;

	/* The view's registry, which the frame reaches. */
	remote = context;
	return remote_ports_open(remote->remotes, reserve, stay, move);
}

static int
child_port_send(
	void *context,
	uint64_t id,
	struct bind_tape *tape)
{
	struct view_remote *remote;

	/* What hears beforeunload is known before the message is read; then the view's registry, which the frame reaches. */
	remote = context;
	cluster_note_hears(remote->home);
	return remote_ports_send(remote->remotes, id, tape);
}

static int
child_port_requeue(
	void *context,
	uint64_t id,
	int64_t seq,
	struct bind_tape *tape)
{
	struct view_remote *remote;

	/* The view's registry, which the frame reaches. */
	remote = context;
	return remote_ports_requeue(remote->remotes, id, seq, tape);
}

static int
child_port_move(
	void *context,
	uint64_t id,
	int64_t next)
{
	struct view_remote *remote;

	/* The view's registry, which the frame reaches. */
	remote = context;
	return remote_ports_move(remote->remotes, id, next);
}

static int
child_port_claim(
	void *context,
	struct bind_window *window,
	uint64_t id,
	int64_t *next)
{
	struct view_remote *remote;

	/* At home in the frame. */
	remote = context;
	return remote_ports_claim(remote->remotes, id, window, remote->number, NULL, next);
}

static void
child_port_close(
	void *context,
	uint64_t id)
{
	struct view_remote *remote;

	/* The view's registry, which the frame reaches. */
	remote = context;
	remote_ports_close(remote->remotes, id);
}

static void
child_port_forget(
	void *context,
	struct bind_window *window)
{
	struct view_remote *remote;

	/* The view's registry, which the frame reaches. */
	remote = context;
	remote_ports_forget(remote->remotes, window);
}

/* Closes the message ports' ends at home in a frame's page, which goes (on the frame's thread). */
static void
remote_forget_page(
	struct view_remote *remote)
{
	/* The frame's ends all. */
	wb_mutex_lock(&remote->remotes->lock);

	view_ports_forget_frame(remote->remotes->ports, remote->number);

	wb_mutex_unlock(&remote->remotes->lock);
}

/*
 * A message for a message port's end at home in a window of the view's agent
 * goes in the queue for the thread that runs the window (the frames' lock held);
 * a bounded one is refused past the queue's bound (ENOBUFS).
 */
static int
remote_route_view(
	void *context,
	void *runner,
	uint64_t id,
	int64_t seq,
	struct bind_tape *tape,
	int bounded)
{
	struct view_remotes *remotes;
	struct remote_up up;
	int status;

	/* A full queue takes no message being sent: the tape stays the caller's. */
	remotes = context;
	if (bounded && remotes->up.count >= REMOTE_UP_MAX)
		return ENOBUFS;

	/* The entry has no frame: its tape and the end. */
	memset(&up, 0, sizeof(up));
	up.kind = REMOTE_UP_PORT;
	up.runner = runner;
	up.port = id;
	up.seq = seq;
	up.tape = *tape;
	status = wb_vector_push(&remotes->up, &up);
	if (status != 0)
		return status;

	/* The queue's now; its thread is woken. */
	bind_tape_init(tape);
	view_frames_ring(remotes->frames, runner);
	return 0;
}

/* An end whose queue was full is cut: a worker's end ends the worker (the frames' lock held). */
static void
remote_route_cut(
	void *context,
	uint64_t id)
{
	struct view_remotes *remotes;

	/* A port of a page's is only cut. */
	remotes = context;
	view_workers_cut(remotes->workers, id);
}

/* A message for a message port's end at home in a frame of another agent goes in the frame's inbox (the frames' lock held). */
static int
remote_route_frame(
	void *context,
	uint64_t frame,
	uint64_t id,
	int64_t seq,
	struct bind_tape *tape,
	int bounded)
{
	struct view_remotes *remotes;
	struct view_remote *remote;
	struct remote_entry entry;
	int status;

	/* A number of no frame is a worker's; one that ended takes nothing. */
	remotes = context;
	remote = remote_find(remotes, frame);
	if (remote == NULL) {
		status = view_workers_port(remotes->workers, frame, id, seq, tape, bounded);
		return status;
	}

	/* The entry: its tape and the end. */
	memset(&entry, 0, sizeof(entry));
	entry.kind = REMOTE_ENTRY_PORT;
	entry.port = id;
	entry.seq = seq;
	entry.tape = *tape;
	status = remote_queue(remote, &entry, bounded);
	if (status != 0)
		return status;

	/* The inbox's now. */
	bind_tape_init(tape);
	return 0;
}

/* Finds a bridge by its number or by its end (0: not looked for; the frames' lock held; the pointer lasts until the table changes). */
static struct remote_bridge *
remote_bridge_find(
	struct view_remotes *remotes,
	uint64_t number,
	uint64_t end)
{
	struct remote_bridge *bridge;
	size_t index;

	/* The table is short. */
	for (index = 0; index < remotes->bridges.count; index++) {
		bridge = wb_vector_at(&remotes->bridges, index);
		if (number != 0U && bridge->number == number)
			return bridge;
		if (end != 0U && bridge->end == end)
			return bridge;
	}

	/* Reports that no bridge is that one. */
	return NULL;
}

/*
 * Makes the row of a bridge and claims its end, which is in transit, for the
 * bridge: at home in no window, so that what is sent to it comes to the queue
 * of the page's own thread (the frames' lock held).  Reports 0, ENOSPC (the
 * view has its most), ENOMEM, or ENOENT (the end is closed).
 */
static int
remote_bridge_add(
	struct view_remotes *remotes,
	uint64_t number,
	uint64_t end,
	uint64_t peer)
{
	struct remote_bridge made;
	struct remote_bridge *bridge;
	int64_t next;
	int error;

	/* A view has only so many. */
	if (remotes->bridges.count >= REMOTE_BRIDGES_MAX)
		return ENOSPC;

	/* The row, before the messages that waited for the end are sent on. */
	made.number = number;
	made.end = end;
	made.peer = peer;
	made.next = 0;
	wb_vector_init(&made.held, sizeof(struct remote_held));
	error = wb_vector_push(&remotes->bridges, &made);
	if (error != 0)
		return error;

	/* The end is the bridge's now: what waited for it goes to the queue, numbered from next. */
	next = 0;
	error = view_ports_claim(remotes->ports, end, NULL, 0U, NULL, &next);
	if (error != 0) {
		wb_vector_pop(&remotes->bridges);
		return error;
	}
	bridge = wb_vector_at(&remotes->bridges, remotes->bridges.count - 1U);
	bridge->next = next;

	/* Succeeded: the bridge is made. */
	return 0;
}

/* Closes a bridge's end, drops what it held, and takes its row out of the table (the frames' lock held). */
static void
remote_bridge_erase(
	struct view_remotes *remotes,
	struct remote_bridge *bridge)
{
	struct remote_held *held;
	struct remote_bridge *last;
	size_t index;

	/* The messages that waited for their turn go, with the ports they carry. */
	for (index = 0; index < bridge->held.count; index++) {
		held = wb_vector_at(&bridge->held, index);
		view_ports_drop_tape(remotes->ports, &held->tape);
		bind_tape_release(&held->tape);
	}
	wb_vector_release(&bridge->held);
	view_ports_close(remotes->ports, bridge->end);

	/* The last row takes its place. */
	last = wb_vector_at(&remotes->bridges, remotes->bridges.count - 1U);
	*bridge = *last;
	wb_vector_pop(&remotes->bridges);
}

/* Ends the bridge a number names, if the view has it (the frames' lock not held). */
static void
remote_bridge_drop(
	struct view_remotes *remotes,
	uint64_t number)
{
	struct remote_bridge *bridge;

	/* The row and its end, under the lock. */
	wb_mutex_lock(&remotes->lock);

	bridge = remote_bridge_find(remotes, number, 0U);
	if (bridge != NULL)
		remote_bridge_erase(remotes, bridge);

	wb_mutex_unlock(&remotes->lock);
}

/*
 * Makes a bridge for each message port a message to the window of another
 * view carries, and puts the bridge's number in the port's place in the tape's
 * head (the frames' lock not held: the numbers come from the registry first).
 * peer is the window the message goes to.  Gives the numbers made (made, the
 * caller's to free, count of them), which the caller drops when the message
 * does not go.  On an error the message's ports are all closed and no bridge
 * is left: ENOSPC (the view has its most), ENOMEM, or ENOENT (a port is
 * closed).
 */
static int
remote_bridge_tape(
	struct view_remotes *remotes,
	struct view_openers *openers,
	uint64_t peer,
	struct bind_tape *tape,
	uint64_t **made,
	size_t *count)
{
	struct remote_bridge *bridge;
	struct bind_tape_item *item;
	uint64_t *ends;
	uint64_t *numbers;
	size_t carried;
	size_t index;
	size_t added;
	int error;

	/* A message that carries no port needs no bridge. */
	*made = NULL;
	*count = 0;
	carried = bind_tape_ports(tape, NULL, 0);
	if (carried == 0)
		return 0;

	/* The ends the head names, and a number for each bridge, before the lock. */
	error = 0;
	ends = malloc(carried * sizeof(*ends));
	numbers = malloc(carried * sizeof(*numbers));
	if (ends == NULL || numbers == NULL)
		error = ENOMEM;
	if (error == 0) {
		(void)bind_tape_ports(tape, ends, carried);
		for (index = 0; index < carried; index++) {
			numbers[index] = 0U;
			if (ends[index] != 0U)
				numbers[index] = opener_bridge(openers);
		}
	}

	/* Each port's end becomes a bridge's. */
	wb_mutex_lock(&remotes->lock);

	added = 0;
	while (error == 0 && added < carried) {
		if (ends[added] != 0U)
			error = remote_bridge_add(remotes, numbers[added], ends[added], peer);
		if (error == 0)
			added++;
	}

	/* One that cannot be made leaves none of the message's ports open. */
	if (error != 0) {
		for (index = 0; index < added; index++) {
			bridge = remote_bridge_find(remotes, numbers[index], 0U);
			if (bridge != NULL)
				remote_bridge_erase(remotes, bridge);
		}
		view_ports_drop_tape(remotes->ports, tape);
	}

	/* The head names the bridges now. */
	if (error == 0) {
		for (index = 0; index < carried; index++) {
			item = wb_vector_at(&tape->items, index + 1U);
			item->number = (double)numbers[index];
		}
	}

	wb_mutex_unlock(&remotes->lock);
	free(ends);
	if (error != 0) {
		free(numbers);
		return error;
	}

	/* Succeeded: the numbers are the caller's. */
	*made = numbers;
	*count = carried;
	return 0;
}

/*
 * Makes this view's side of each bridge a message from the window of another
 * view carries, and puts in its place in the tape's head the end of a new
 * pair, which the message's port is to stand for.  A bridge that cannot be
 * made (the view has its most) leaves the port's other end closed, so the
 * port is silent and the message arrives; 0, for which no port can be made,
 * only when there is no number or no pair.  peer is the window the message
 * came from.  The frames' lock not held.
 */
static void
remote_bridge_adopt(
	struct view_remotes *remotes,
	uint64_t peer,
	struct bind_tape *tape)
{
	struct bind_tape_item *item;
	uint64_t number;
	uint64_t mine;
	uint64_t theirs;
	size_t carried;
	size_t index;
	int error;

	/* Each bridge the head names, under the lock. */
	carried = bind_tape_ports(tape, NULL, 0);
	wb_mutex_lock(&remotes->lock);

	for (index = 0; index < carried; index++) {
		item = wb_vector_at(&tape->items, index + 1U);
		number = 0U;
		if (item->type == BIND_TAPE_NUMBER)
			number = (uint64_t)item->number;

		/* A new pair: one end the bridge's, the other the page's. */
		theirs = 0U;
		mine = 0U;
		error = ENOENT;
		if (number != 0U)
			error = view_ports_open(remotes->ports, 0U, &mine, &theirs);
		if (error == 0) {
			error = remote_bridge_add(remotes, number, mine, peer);
			if (error != 0)
				view_ports_close(remotes->ports, mine);
		}
		item->number = (double)theirs;
	}

	wb_mutex_unlock(&remotes->lock);
}

/*
 * Sends a bridge's message to the window of the other view (tape NULL: the end
 * of the bridge).  The tape is the callee's, released on either outcome.  A
 * message that cannot go cuts the bridge, and the other side is told of its
 * end, once.  The frames' lock not held.
 */
static void
remote_bridge_send(
	struct view_remotes *remotes,
	struct view_openers *openers,
	uint64_t number,
	uint64_t peer,
	struct bind_tape *tape)
{
	struct remote_up *up;
	struct opener_parcel parcel;
	uint64_t *made;
	size_t count;
	size_t index;
	int error;

	/* The message, as the queue keeps it, its own ports bridged. */
	made = NULL;
	count = 0;
	error = 0;
	up = calloc(1, sizeof(*up));
	if (up == NULL) {
		error = ENOMEM;
		if (tape != NULL)
			remote_drop_tape(remotes, tape);
	}
	if (error == 0 && tape != NULL)
		error = remote_bridge_tape(remotes, openers, peer, tape, &made, &count);

	/* It waits in the window's queue, which a new document of the window leaves it in. */
	if (error == 0) {
		up->kind = REMOTE_UP_PORT;
		up->port = number;
		bind_tape_init(&up->tape);
		up->nobody = 1;
		if (tape != NULL) {
			up->tape = *tape;
			up->nobody = 0;
			bind_tape_init(tape);
		}
		memset(&parcel, 0, sizeof(parcel));
		parcel.kind = OPENER_PARCEL_PORT;
		parcel.bytes = remote_tape_weight(&up->tape);
		parcel.payload = up;
		parcel.release = remote_opener_free;

		/* The registry owns the payload now, whether it takes it or not. */
		error = opener_post(openers, remotes->frames, peer, &parcel);
		up = NULL;
	}

	/* A tape that did not go on is let go (its ports were closed or bridged above). */
	if (tape != NULL) {
		bind_tape_release(tape);
		bind_tape_init(tape);
	}
	if (error == 0) {
		free(made);
		return;
	}

	/* The message's bridges and its own bridge end; the other side hears of the end, once. */
	for (index = 0; index < count; index++) {
		if (made[index] != 0U)
			remote_bridge_drop(remotes, made[index]);
	}
	free(made);
	free(up);
	remote_bridge_drop(remotes, number);
	if (tape != NULL) {
		/* The sender hears that its port was cut; a window that has gone is not news. */
		if (error != ENOENT)
			view_report(remotes->view, REMOTE_PORT_CUT);
		remote_bridge_send(remotes, openers, number, peer, NULL);
	}
}

/* Takes out of a bridge's held messages the one numbered seq (0: the lowest numbered); reports 1 with it (the frames' lock held). */
static int
remote_bridge_take_held(
	struct remote_bridge *bridge,
	int64_t seq,
	struct bind_tape *tape)
{
	struct remote_held *held;
	struct remote_held *last;
	int64_t lowest;
	size_t index;
	size_t found;

	/* The one asked for, or the lowest. */
	found = bridge->held.count;
	lowest = 0;
	for (index = 0; index < bridge->held.count; index++) {
		held = wb_vector_at(&bridge->held, index);
		if (seq != 0 && held->seq == seq) {
			found = index;
			break;
		}

		/* With none asked for, the one with the lowest number so far. */
		if (seq == 0 && (found == bridge->held.count || held->seq < lowest)) {
			found = index;
			lowest = held->seq;
		}
	}
	if (found == bridge->held.count)
		return 0;

	/* It goes out of the list, the last one taking its place. */
	held = wb_vector_at(&bridge->held, found);
	*tape = held->tape;
	last = wb_vector_at(&bridge->held, bridge->held.count - 1U);
	*held = *last;
	wb_vector_pop(&bridge->held);

	/* Succeeded: the tape is the caller's. */
	return 1;
}

/*
 * Sends what a bridge's end received over to the other view, in the order of
 * its numbers: one ahead of its turn waits.  Reports 1 when the end is a
 * bridge's (the tape is then taken or left to the caller to release), else 0.
 * The frames' lock not held; only the page's own thread calls it.
 */
static int
remote_bridge_forward(
	struct view_remotes *remotes,
	uint64_t end,
	int64_t seq,
	struct bind_tape *tape)
{
	struct view_openers *openers;
	struct remote_bridge *bridge;
	struct remote_held kept;
	struct bind_tape next;
	uint64_t number;
	uint64_t peer;
	int found;
	int error;

	/* Only a bridge's end. */
	wb_mutex_lock(&remotes->lock);

	bridge = remote_bridge_find(remotes, 0U, end);
	if (bridge == NULL) {
		wb_mutex_unlock(&remotes->lock);
		return 0;
	}

	/* A message whose turn passed is dropped, one ahead of its turn waits. */
	if (seq < bridge->next) {
		view_ports_drop_tape(remotes->ports, tape);
		wb_mutex_unlock(&remotes->lock);
		return 1;
	}
	openers = view_instance_of(remotes->view)->openers;
	number = bridge->number;
	peer = bridge->peer;
	if (seq > bridge->next) {
		kept.seq = seq;
		kept.tape = *tape;
		error = wb_vector_push(&bridge->held, &kept);
		if (error == 0) {
			bind_tape_init(tape);
		} else {
			/* One that cannot be kept would leave a gap: the bridge ends. */
			view_ports_drop_tape(remotes->ports, tape);
			remote_bridge_erase(remotes, bridge);
		}

		wb_mutex_unlock(&remotes->lock);
		if (error != 0) {
			view_report(remotes->view, REMOTE_PORT_CUT);
			remote_bridge_send(remotes, openers, number, peer, NULL);
		}
		return 1;
	}

	/* Its turn: it goes, and then those that waited behind it. */
	next = *tape;
	bind_tape_init(tape);
	found = 1;
	while (found) {
		number = bridge->number;
		peer = bridge->peer;
		bridge->next++;

		wb_mutex_unlock(&remotes->lock);
		remote_bridge_send(remotes, openers, number, peer, &next);
		wb_mutex_lock(&remotes->lock);

		/* The send may have ended the bridge; the table may have moved. */
		found = 0;
		bridge = remote_bridge_find(remotes, number, 0U);
		if (bridge != NULL)
			found = remote_bridge_take_held(bridge, bridge->next, &next);
	}

	wb_mutex_unlock(&remotes->lock);

	/* Succeeded: the end's messages went on. */
	return 1;
}

/*
 * Takes a parcel of a bridge from the window of another view (the page's own
 * thread): its message goes out of the view's end of the bridge, to the port
 * the bridge stands for; one that says the bridge ends ends it.  A parcel of a
 * bridge the view does not have is answered with the end, so that the sender
 * lets it go.
 */
static void
remote_bridge_receive(
	struct view_remotes *remotes,
	uint64_t sender,
	struct remote_up *up)
{
	struct view_openers *openers;
	struct remote_bridge *bridge;
	uint64_t end;
	int known;

	/* The bridge, if the view has it, and only from the window at its other side. */
	openers = view_instance_of(remotes->view)->openers;
	known = 0;
	end = 0U;
	wb_mutex_lock(&remotes->lock);

	bridge = remote_bridge_find(remotes, up->port, 0U);
	if (bridge != NULL) {
		known = 1;
		if (bridge->peer == sender)
			end = bridge->end;
	}

	wb_mutex_unlock(&remotes->lock);

	/* An unknown one is told it is gone; a parcel that says so itself is not answered. */
	if (!known) {
		if (!up->nobody)
			remote_bridge_send(remotes, openers, up->port, sender, NULL);
		return;
	}

	/* Another window's parcel is not this bridge's. */
	if (end == 0U)
		return;

	/* The end of the bridge. */
	if (up->nobody) {
		remote_bridge_drop(remotes, up->port);
		return;
	}

	/* The message, its ports bridged back, out of the view's end. */
	remote_bridge_adopt(remotes, sender, &up->tape);
	wb_mutex_lock(&remotes->lock);

	(void)view_ports_send(remotes->ports, end, &up->tape);

	wb_mutex_unlock(&remotes->lock);
}

/* Whether a bridge still has messages to send over: held for their turn, or in the queue (the frames' lock held). */
static int
remote_bridge_waits(
	struct view_remotes *remotes,
	const struct remote_bridge *bridge)
{
	const struct remote_up *up;
	size_t index;

	/* Those kept for their turn. */
	if (bridge->held.count != 0U)
		return 1;

	/* Those the queue holds for its end. */
	for (index = 0; index < remotes->up.count; index++) {
		up = wb_vector_at(&remotes->up, index);
		if (up->kind == REMOTE_UP_PORT && up->port == bridge->end)
			return 1;
	}

	/* Succeeded: nothing waits. */
	return 0;
}

/* Wakes the page's own thread to look at the bridges, when the view has any (the frames' lock held). */
static void
remote_bridges_ring(
	struct view_remotes *remotes)
{
	/* A port closed may have been the other end of a bridge's. */
	if (remotes->bridges.count != 0U)
		view_frames_ring(remotes->frames, NULL);
}

/*
 * Delivers an entry of the queue for a message port's end (the thread that
 * runs the window, the agent held): to the window the end is at home in,
 * or, when the end moved on, to its home now; a bridge's end sends it on to
 * the other view.
 */
static void
remote_deliver_port(
	struct view_remotes *remotes,
	void *runner,
	struct remote_up *up)
{
	struct bind_window *window;
	struct vm_heap *heap;
	struct vm_agent *agent;
	struct vm_cover cover;
	vm_value kept_realm;
	size_t mark;
	int bridged;

	/* A bridge's end has no home here: what it receives goes to the other view (the page's own thread has it). */
	bridged = remote_bridge_forward(remotes, up->port, up->seq, &up->tape);
	if (bridged)
		return;

	/* The end's home, under the lock. */
	wb_mutex_lock(&remotes->lock);

	window = view_ports_home(remotes->ports, up->port, 0, runner, 1);
	if (window == NULL)
		view_ports_resend(remotes->ports, up->port, up->seq, &up->tape);

	wb_mutex_unlock(&remotes->lock);
	if (window == NULL)
		return;

	/* The message is a task of the window's agent. */
	heap = window->realm->heap;
	agent = vm_heap_agent(heap);
	vm_agent_task_begin(agent);
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &kept_realm);
	if (window->realm->managed)
		vm_keep(&kept_realm, window->realm);
	cover = vm_cover_task_begin(heap);
	(void)bind_port_deliver_covered(cover, window, up->port, up->seq, &up->tape);
	vm_cover_task_end(heap, cover);
	vm_pin_leave(heap, mark);
	vm_agent_task_end(agent);
}

/* Delivers an entry of a frame's inbox for a message port's end (on the frame's thread, its task begun). */
static void
remote_round_port(
	struct view_remote *remote,
	struct remote_entry *entry)
{
	struct view_remotes *remotes;
	struct bind_window *window;
	struct vm_heap *heap;
	struct vm_cover cover;
	vm_value kept_realm;
	size_t mark;

	/* The end's home, under the lock. */
	remotes = remote->remotes;
	wb_mutex_lock(&remotes->lock);

	window = view_ports_home(remotes->ports, entry->port, remote->number, NULL, 0);
	if (window == NULL)
		view_ports_resend(remotes->ports, entry->port, entry->seq, &entry->tape);

	wb_mutex_unlock(&remotes->lock);
	if (window == NULL)
		return;

	/* The window is the frame's own (its page's or one of its iframes'). */
	heap = window->realm->heap;
	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &kept_realm);
	if (window->realm->managed)
		vm_keep(&kept_realm, window->realm);
	cover = vm_cover_task_begin(heap);
	(void)bind_port_deliver_covered(cover, window, entry->port, entry->seq, &entry->tape);
	vm_cover_task_end(heap, cover);
	vm_pin_leave(heap, mark);
}

/* Gives an iframe element of the view's agent the number windows of other agents name its window by, if it has none yet. */
static uint64_t
remote_element_number(
	struct view_remotes *remotes,
	struct dom_element *element)
{
	uint64_t number;

	/* From the frames' counter, so that it is no other frame's; kept for good. */
	wb_mutex_lock(&remotes->lock);

	if (element->frame_number == 0)
		element->frame_number = remotes->next_number++;
	number = element->frame_number;

	wb_mutex_unlock(&remotes->lock);
	return number;
}

/* What a list of a frame's relatives' frames is made with. */
struct remote_slots_make {
	struct view_remotes *remotes;
	struct view_remote *remote;
	struct wb_vector *slots;
};

/* Adds an iframe element's slot to a list. */
static int
remote_slots_visit(
	struct dom_element *element,
	void *argument)
{
	struct remote_slots_make *make;
	struct remote_slot slot;
	struct bind_window *child;

	/* The frame itself, another frame of other agents, or a window of the view's agent. */
	make = argument;
	memset(&slot, 0, sizeof(slot));
	if (element == make->remote->element) {
		slot.number = make->remote->number;
	} else if (element->frame_remote != NULL) {
		slot.number = ((const struct view_remote *)element->frame_remote)->number;
	} else {
		slot.number = remote_element_number(make->remotes, element);
		slot.runner = bind_element_runner(element);
		child = bind_frame_child(&element->node);
		if (child != NULL)
			slot.length = (int)bind_window_frame_count(child);
	}
	return wb_vector_push(make->slots, &slot);
}

/*
 * Makes again the lists of the frames of a frame's parent's document and its top's, which its window names by number
 * (the view's agent held), unless no iframe went in or out of the documents since they were made (their embed
 * generations; force: whatever they were made of).  A list that cannot be made stays as it was.
 */
static void
remote_slots_refresh(
	struct view_remotes *remotes,
	struct view_remote *remote,
	int force)
{
	struct remote_slots_make make;
	struct bind_window *parent;
	struct bind_window *top;
	struct wb_vector parent_slots;
	struct wb_vector top_slots;
	struct wb_vector old_parent;
	struct wb_vector old_top;
	uint64_t parent_number;
	int error;

	/* The windows the lists are of. */
	if (remote->element == NULL || remote->page == NULL)
		return;
	parent = remote->element->node.document->view;
	top = remote->page->window;
	if (parent == NULL || top == NULL || parent->detached || top->detached || parent->document == NULL || top->document == NULL)
		return;
	if (!force && remote->slots_parent_document == parent->document && remote->slots_top_document == top->document &&
	    remote->slots_parent_generation == parent->document->embed_generation && remote->slots_top_generation == top->document->embed_generation)
		return;

	/* The lists, each in one walk; the number its parent's iframe has among its top's frames. */
	wb_vector_init(&parent_slots, sizeof(struct remote_slot));
	wb_vector_init(&top_slots, sizeof(struct remote_slot));
	make.remotes = remotes;
	make.remote = remote;
	make.slots = &parent_slots;
	error = bind_window_frame_each(parent, remote_slots_visit, &make);
	if (error == 0) {
		make.slots = &top_slots;
		error = bind_window_frame_each(top, remote_slots_visit, &make);
	}
	if (error != 0) {
		wb_vector_release(&parent_slots);
		wb_vector_release(&top_slots);
		return;
	}
	parent_number = 0;
	if (parent != top && parent->frame != NULL)
		parent_number = remote_element_number(remotes, parent->frame);

	/* Swapped in under the lock, the old ones let go outside it. */
	wb_mutex_lock(&remotes->lock);

	old_parent = remote->parent_slots;
	old_top = remote->top_slots;
	remote->parent_slots = parent_slots;
	remote->top_slots = top_slots;
	remote->parent_number = parent_number;
	remote->slots_parent_document = parent->document;
	remote->slots_top_document = top->document;
	remote->slots_parent_generation = parent->document->embed_generation;
	remote->slots_top_generation = top->document->embed_generation;

	wb_mutex_unlock(&remotes->lock);
	wb_vector_release(&old_parent);
	wb_vector_release(&old_top);
}

/* Makes the lists of every frame of a page again but one (the iframes a frame names changed; not force: only if a document changed). */
static void
remote_slots_update(
	struct view_remotes *remotes,
	struct page *page,
	const struct view_remote *except,
	int force)
{
	struct view_remote *remote;
	size_t index;

	for (index = 0; index < remotes->live.count; index++) {
		remote = *(struct view_remote **)wb_vector_at(&remotes->live, index);
		if (remote != except && remote->page == page && remote->element != NULL)
			remote_slots_refresh(remotes, remote, force);
	}
}

/* Marks the lists of every frame of a page as made of nothing: the next look makes them again. */
static void
remote_slots_stale(
	struct view_remotes *remotes,
	struct page *page)
{
	struct view_remote *remote;
	size_t index;

	wb_mutex_lock(&remotes->lock);

	for (index = 0; index < remotes->live.count; index++) {
		remote = *(struct view_remote **)wb_vector_at(&remotes->live, index);
		if (remote->page == page) {
			remote->slots_parent_document = NULL;
			remote->slots_top_document = NULL;
		}
	}

	wb_mutex_unlock(&remotes->lock);
}

/* Finds a frame's relative that a number names, among the frames of its parent's document (*via: BIND_REMOTE_PARENT) or its top's (BIND_REMOTE_TOP); NULL for none (the frames' lock held). */
static const struct remote_slot *
remote_slot_find(
	const struct view_remote *remote,
	uint64_t number,
	int *via)
{
	const struct remote_slot *slot;
	size_t index;

	/* Its parent's first. */
	for (index = 0; index < remote->parent_slots.count; index++) {
		slot = wb_vector_at(&remote->parent_slots, index);
		if (slot->number == number) {
			if (via != NULL)
				*via = BIND_REMOTE_PARENT;
			return slot;
		}
	}
	for (index = 0; index < remote->top_slots.count; index++) {
		slot = wb_vector_at(&remote->top_slots, index);
		if (slot->number == number) {
			if (via != NULL)
				*via = BIND_REMOTE_TOP;
			return slot;
		}
	}

	/* Neither has it. */
	return NULL;
}

/* Finds a live frame by its number (the frames' lock held). */
static struct view_remote *
remote_find(
	struct view_remotes *remotes,
	uint64_t number)
{
	struct view_remote *remote;
	size_t index;

	/* The list is short (the view's bound). */
	for (index = 0; index < remotes->live.count; index++) {
		remote = *(struct view_remote **)wb_vector_at(&remotes->live, index);
		if (remote->number == number)
			return remote;
	}

	/* Reports that the view has no frame of that number. */
	return NULL;
}

/* Puts an entry in a frame's inbox and wakes its cluster; a bounded one that finds no room past the inbox's bound is refused (ENOBUFS). */
static int
remote_queue(
	struct view_remote *remote,
	struct remote_entry *entry,
	int bounded)
{
	int room;
	int error;

	/* The inbox, under the frame's lock. */
	wb_mutex_lock(&remote->lock);

	room = 1;
	if (bounded && remote->inbox.count >= REMOTE_INBOX_MAX)
		room = remote_make_room(remote, entry);
	error = ENOBUFS;
	if (room)
		error = wb_vector_push(&remote->inbox, entry);
	if (error == 0)
		cluster_wake(remote->cluster, 1);

	wb_mutex_unlock(&remote->lock);
	return error;
}

/*
 * Makes room in a full inbox (its lock held) for what the person did.  The
 * oldest move of the pointer goes: a later one stands for it.  Without one, a
 * press or a release takes the place of the oldest of its own kind, or goes past
 * the bound when it is the first (so by one of each kind at most): one that was
 * lost would leave the keys that follow it to another document.  Reports whether
 * the entry goes in.
 */
static int
remote_make_room(
	struct view_remote *remote,
	const struct remote_entry *entry)
{
	struct remote_entry *other;
	size_t index;
	size_t found;
	int pointing;
	int same;

	/* A press or a release, a key or a text; a move, a turn of the wheel or a message waits for no room. */
	if (remote_entry_moves(entry))
		return 0;
	pointing = 0;
	if (entry->kind == REMOTE_ENTRY_TOUCH || (entry->kind == REMOTE_ENTRY_POINTER && strcmp(entry->type, "wheel") != 0))
		pointing = 1;
	if (!pointing && entry->kind != REMOTE_ENTRY_KEY && entry->kind != REMOTE_ENTRY_TEXT)
		return 0;

	/* The oldest move, or the oldest of the same kind. */
	found = remote->inbox.count;
	for (index = 0; index < remote->inbox.count; index++) {
		other = wb_vector_at(&remote->inbox, index);
		if (remote_entry_moves(other)) {
			found = index;
			break;
		}
		same = pointing && other->kind == entry->kind && other->touch == entry->touch && strcmp(other->type, entry->type) == 0;
		if (same && found == remote->inbox.count)
			found = index;
	}
	if (found == remote->inbox.count)
		return pointing;

	/* It goes, and the later ones move up. */
	other = wb_vector_at(&remote->inbox, found);
	remote_entry_free(other);
	memmove(other, other + 1, (remote->inbox.count - found - 1U) * sizeof(*other));
	remote->inbox.count--;
	return 1;
}

/* Tells whether an entry is a move of the mouse or of a finger. */
static int
remote_entry_moves(
	const struct remote_entry *entry)
{
	if (entry->kind == REMOTE_ENTRY_TOUCH)
		return entry->touch == PAGE_TOUCH_MOVE;
	if (entry->kind == REMOTE_ENTRY_POINTER)
		return strcmp(entry->type, "mousemove") == 0;
	return 0;
}

/*
 * Puts a later move of the mouse in the place of the move that waits last in
 * the frame's inbox, as the view's own mailbox does: 1, or 0 when the entry
 * is no move or none waits there with the same buttons and modifiers.  The
 * later one stands for both; whatever came between (a press, a release, a
 * wheel, a key, the mouse leaving) keeps them apart, as only the last entry
 * is looked at.
 */
static int
remote_move_join(
	struct view_remote *remote,
	const struct remote_entry *entry)
{
	struct remote_entry *last;
	int order;
	int moves;
	int joined;

	/* Only a move of the mouse (a finger's is another kind of entry). */
	if (entry->kind != REMOTE_ENTRY_POINTER)
		return 0;
	order = strcmp(entry->type, "mousemove");
	if (order != 0)
		return 0;

	/* The inbox's last entry, under the frame's lock (the frame's thread was woken for it). */
	joined = 0;
	wb_mutex_lock(&remote->lock);

	if (remote->inbox.count > 0) {
		last = wb_vector_at(&remote->inbox, remote->inbox.count - 1U);
		moves = last->kind == REMOTE_ENTRY_POINTER && strcmp(last->type, "mousemove") == 0;
		if (moves && last->pointer.buttons == entry->pointer.buttons && last->pointer.modifiers == entry->pointer.modifiers &&
		    last->pointer.contact == entry->pointer.contact) {
			last->pointer = entry->pointer;
			last->still = entry->still;
			joined = 1;
		}
	}

	wb_mutex_unlock(&remote->lock);
	return joined;
}

/*
 * Queues an entry of a frame for the view's agent (on the frame's thread),
 * to be delivered by the thread that runs its parent's document (its
 * top's for one to the top), which is woken; dropped once the frame ended
 * (ENOENT), and a message or a navigation past the queue's bound (ENOBUFS).
 */
static int
remote_up(
	struct view_remote *remote,
	struct remote_up *up)
{
	struct view_remotes *remotes;
	const struct remote_slot *slot;
	int bounded;
	int error;

	/* What hears beforeunload is known before the view's agent acts on the entry. */
	cluster_note_hears(remote->home);

	/* The entry holds the frame. */
	remotes = remote->remotes;
	up->remote = remote;
	wb_mutex_lock(&remotes->lock);

	slot = NULL;
	if (up->target == BIND_REMOTE_WINDOW)
		slot = remote_slot_find(remote, up->window, NULL);
	bounded = up->kind == REMOTE_UP_MESSAGE || up->kind == REMOTE_UP_NAVIGATE;
	if (!remote->attached || (up->target == BIND_REMOTE_WINDOW && slot == NULL)) {
		error = ENOENT;
	} else if (bounded && remotes->up.count >= REMOTE_UP_MAX) {
		error = ENOBUFS;
	} else {
		up->runner = NULL;
		if (up->target == BIND_REMOTE_WINDOW)
			up->runner = slot->runner;
		else if (up->target != BIND_REMOTE_TOP)
			up->runner = remote->runner;
		portable_atomic_fetch_add(&remote->refs, 1U, PORTABLE_RELAXED);
		error = wb_vector_push(&remotes->up, up);
		if (error != 0)
			portable_atomic_fetch_sub(&remote->refs, 1U, PORTABLE_RELAXED);
		else
			view_frames_ring(remotes->frames, up->runner);
	}

	wb_mutex_unlock(&remotes->lock);
	if (error != 0) {
		up->remote = NULL;
		remote_up_discard(remotes, up);

		/* Reports why the entry was not queued. */
		return error;
	}

	/* Succeeded: the entry is queued. */
	return 0;
}

/* Lets go of an entry of the queue and its hold on its frame. */
static void
remote_up_free(
	struct remote_up *up)
{
	/* Its strings and its tape, then the frame. */
	bind_tape_release(&up->tape);
	free(up->origin);
	free(up->target_origin);
	free(up->url);
	free(up->name);
	free(up->source);
	free(up->base);
	free(up->method);
	free(up->content_type);
	free(up->body);
	free(up->referrer);
	free(up->rules);
	if (up->data != NULL) {
		bind_clipboard_data_release(up->data);
		free(up->data);
		up->data = NULL;
	}
	if (up->remote != NULL)
		remote_release(up->remote);
	up->remote = NULL;
}

/* Closes the message ports a tape carries, which nobody reads (the frames' lock not held). */
static void
remote_drop_tape(
	struct view_remotes *remotes,
	const struct bind_tape *tape)
{
	/* The ends the head names, under the lock. */
	wb_mutex_lock(&remotes->lock);

	view_ports_drop_tape(remotes->ports, tape);
	remote_bridges_ring(remotes);

	wb_mutex_unlock(&remotes->lock);
}

/* Lets go of an entry of the queue that nobody read, and the message ports its tape carries (the frames' lock not held). */
static void
remote_up_discard(
	struct view_remotes *remotes,
	struct remote_up *up)
{
	/* The ends first, then the entry. */
	remote_drop_tape(remotes, &up->tape);
	remote_up_free(up);
}

/* Lets go of an inbox's entry that nobody read, and the message ports its tape carries (the frames' lock not held). */
static void
remote_entry_discard(
	struct view_remotes *remotes,
	struct remote_entry *entry)
{
	/* A message for an end is sent again (the end may have moved on, and the message keeps its place there). */
	if (entry->kind == REMOTE_ENTRY_PORT) {
		remote_entry_resend(remotes, entry);
		return;
	}

	/* The ends first, then the entry. */
	remote_drop_tape(remotes, &entry->tape);
	remote_entry_free(entry);
}

/* Sends an inbox's entry for a message port's end again, and lets go of it (the frames' lock not held). */
static void
remote_entry_resend(
	struct view_remotes *remotes,
	struct remote_entry *entry)
{
	/* To the end's home now, kept for it, or dropped, under the lock. */
	wb_mutex_lock(&remotes->lock);

	view_ports_resend(remotes->ports, entry->port, entry->seq, &entry->tape);

	wb_mutex_unlock(&remotes->lock);
	remote_entry_free(entry);
}

/* Lets go of an inbox's entry. */
static void
remote_entry_free(
	struct remote_entry *entry)
{
	/* Its strings, its bytes and its tape. */
	free(entry->url);
	free(entry->mime);
	free(entry->name);
	free(entry->body);
	free(entry->ancestor_urls);
	free(entry->ancestor_origins);
	free(entry->ancestor_list);
	free(entry->headers);
	free(entry->referrer);
	bind_tape_release(&entry->tape);
	free(entry->origin);
	free(entry->target);
	free(entry->key);
	free(entry->code);
	free(entry->answer);
	free(entry->text);
	if (entry->clipboard != NULL) {
		bind_clipboard_data_release(entry->clipboard);
		free(entry->clipboard);
	}
	memset(entry, 0, sizeof(*entry));
}

/* Writes the origin a response's document has, which its agent is chosen by: *origin is a copy the caller frees, or NULL for an opaque one. */
static int
cluster_origin(
	const char *url,
	char **origin)
{
	struct bind_origin of;
	struct net_url parsed;
	int error;

	/* A URL that does not parse gives its document an opaque origin. */
	*origin = NULL;
	error = net_url_parse(url, strlen(url), NULL, &parsed);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		return 0;

	/* Only a web origin is shared by documents. */
	error = bind_origin_of_url(&parsed, &of);
	net_url_release(&parsed);
	if (error != 0)
		return error;
	if (of.kind != BIND_ORIGIN_TUPLE)
		return 0;

	/* Its text. */
	*origin = remote_strdup(of.text, strlen(of.text));
	if (*origin == NULL)
		return ENOMEM;

	/* Succeeded: the origin's text is the caller's. */
	return 0;
}

/*
 * Finds the cluster of a page's frames of an origin (NULL: an opaque one,
 * which has none yet), or makes it, and counts one frame more in it (the
 * view's agent held).  The origin is the cluster's, or freed, from now on.
 */
static int
cluster_find(
	struct view_remotes *remotes,
	struct page *page,
	char *origin,
	struct view_cluster **cluster)
{
	struct view_cluster *found;
	size_t index;
	int same;
	int error;

	/* One of the page and the origin that frames are in (only the holder of the view's agent changes the list). */
	*cluster = NULL;
	for (index = 0; index < remotes->clusters.count && origin != NULL; index++) {
		found = *(struct view_cluster **)wb_vector_at(&remotes->clusters, index);
		if (found->page != page || found->origin == NULL || found->assigned == 0)
			continue;
		same = strcmp(found->origin, origin) == 0;
		if (same) {
			*cluster = found;
			break;
		}
	}

	/* Else a new one. */
	if (*cluster != NULL) {
		free(origin);
	} else {
		error = cluster_create(remotes, page, origin, cluster);
		if (error != 0)
			return error;
	}

	/* The frame's place there. */
	wb_mutex_lock(&remotes->lock);

	(*cluster)->assigned++;

	wb_mutex_unlock(&remotes->lock);

	/* Succeeded: the cluster takes the frame. */
	return 0;
}

/* Makes a cluster without a thread or frames yet, in the list (the view's agent held).  The origin is the cluster's, or freed, from now on. */
static int
cluster_create(
	struct view_remotes *remotes,
	struct page *page,
	char *origin,
	struct view_cluster **cluster)
{
	struct view_cluster *made;
	int error;

	/* The record and its lock. */
	made = calloc(1, sizeof(*made));
	if (made == NULL) {
		free(origin);
		return ENOMEM;
	}
	made->remotes = remotes;
	made->number = remotes->next_cluster++;
	made->page = page;
	made->origin = origin;
	made->due_ns = UINT64_MAX;
	wb_vector_init(&made->members, sizeof(struct view_remote *));
	error = wb_mutex_init(&made->lock);
	if (error == 0)
		error = wb_cond_init(&made->changed);
	if (error == 0)
		error = wb_cond_init(&made->over);

	/* The client its frames' requests go through. */
	if (error == 0)
		error = net_loader_client_open(page->loader, cluster_notify, made, &made->client);
	if (error != 0) {
		cluster_free(made);
		return error;
	}

	/* Its place in the list. */
	wb_mutex_lock(&remotes->lock);

	error = wb_vector_push(&remotes->clusters, &made);

	wb_mutex_unlock(&remotes->lock);
	if (error != 0) {
		cluster_free(made);
		return error;
	}

	/* Succeeded: frames may enter it. */
	*cluster = made;
	return 0;
}

/* Starts a cluster's thread, when it has none yet (the view's agent held): 0, ENOMEM or EAGAIN. */
static int
cluster_start(
	struct view_cluster *cluster)
{
	size_t stack;
	int error;

	/* The thread its first frame started serves the others. */
	if (cluster->started)
		return 0;

	/* The thread, with the page's own script thread's stack. */
	stack = WB_SCRIPT_STACK_64;
	if (sizeof(void *) < 8U)
		stack = WB_SCRIPT_STACK_32;
	error = wb_thread_start("browser-script", stack, cluster_run, cluster, &cluster->thread);
	if (error != 0)
		return error == ENOMEM ? error : EAGAIN;

	/* Succeeded: the thread waits for work. */
	cluster->started = 1;
	return 0;
}

/* Puts a new frame, already counted in the cluster, among its members and wakes its thread, started when it is the first (the view's agent held). */
static int
cluster_enter(
	struct view_cluster *cluster,
	struct view_remote *remote)
{
	int error;

	/* Its place, which holds the frame. */
	wb_mutex_lock(&cluster->lock);

	error = wb_vector_push(&cluster->members, &remote);
	if (error == 0) {
		portable_atomic_fetch_add(&remote->refs, 1U, PORTABLE_RELAXED);
		cluster->rung = 1;
		cluster->queued = 1;
		wb_cond_signal(&cluster->changed);
	}

	wb_mutex_unlock(&cluster->lock);
	if (error != 0)
		return error;

	/* The thread; one that does not start leaves the cluster without the frame, its only one. */
	error = cluster_start(cluster);
	if (error != 0) {
		wb_vector_pop(&cluster->members);
		portable_atomic_fetch_sub(&remote->refs, 1U, PORTABLE_RELAXED);
		return error;
	}

	/* Succeeded: the thread has the frame. */
	return 0;
}

/*
 * Has a frame be in the cluster of an origin (NULL: an opaque one), for its
 * next document (the view's agent held).  One whose cluster is another's
 * moves: its home's thread ends its page and hands it over.  A frame whose
 * origin stays, or stays an opaque one, stays.  The origin is freed or the
 * cluster's from now on.
 */
static int
cluster_move(
	struct view_remotes *remotes,
	struct view_remote *remote,
	char *origin)
{
	struct view_cluster *left;
	struct view_cluster *target;
	int same;
	int error;

	/* The one it is to be in already. */
	left = remote->cluster;
	same = origin == NULL && left->origin == NULL;
	if (origin != NULL && left->origin != NULL)
		same = strcmp(origin, left->origin) == 0;
	if (same) {
		free(origin);
		return 0;
	}

	/* The other, whose thread waits for it. */
	error = cluster_find(remotes, remote->page, origin, &target);
	if (error != 0)
		return error;
	error = cluster_start(target);
	if (error != 0) {
		cluster_leave(target);
		return error;
	}

	/* From now on the frame's inbox is the other's; the last frame that leaves ends the cluster it leaves. */
	wb_mutex_lock(&remotes->lock);

	wb_mutex_lock(&remote->lock);
	remote->cluster = target;
	wb_mutex_unlock(&remote->lock);
	left->assigned--;
	if (left->assigned == 0) {
		wb_mutex_lock(&left->lock);
		left->closing = 1;
		wb_mutex_unlock(&left->lock);
		cluster_wake(left, 1);
	}

	/* The thread that has the frame hands it over. */
	cluster_wake(remote->home, 1);

	wb_mutex_unlock(&remotes->lock);

	/* Succeeded: what is queued for the frame goes to the other's thread. */
	return 0;
}

/* Takes back a frame's place in a cluster that did not get the frame; a cluster made for it goes (the view's agent held). */
static void
cluster_leave(
	struct view_cluster *cluster)
{
	int last;

	/* The count. */
	wb_mutex_lock(&cluster->remotes->lock);

	cluster->assigned--;
	last = cluster->assigned == 0;

	wb_mutex_unlock(&cluster->remotes->lock);

	/* Nobody else is in one made for it. */
	if (last)
		cluster_end(cluster);
}

/* Wakes a cluster's thread; queued: for an entry of an inbox, or a frame that ended or moved, which ends a round of timers early. */
static void
cluster_wake(
	struct view_cluster *cluster,
	int queued)
{
	wb_mutex_lock(&cluster->lock);

	cluster->rung = 1;
	if (queued)
		cluster->queued = 1;
	wb_cond_signal(&cluster->changed);

	wb_mutex_unlock(&cluster->lock);
}

/*
 * Asks the task a cluster runs to end, and wakes it out of the request it
 * waits for: when it is a frame's (NULL: whichever's), and, unless unloads
 * is set, not when it is the unload of a frame that ends, which has a
 * deadline of its own (the frames' lock may be held).
 */
static void
cluster_terminate(
	struct view_cluster *cluster,
	const struct view_remote *remote,
	int unloads)
{
	uint32_t task;
	int asked;

	/* The agent stays while the lock is held (its thread lets it go under it). */
	wb_mutex_lock(&cluster->lock);

	asked = (remote == NULL || cluster->current == remote) && (unloads || !cluster->unloading);
	if (asked && cluster->agent != NULL) {
		task = vm_agent_task_current(cluster->agent);
		if (task != 0)
			vm_agent_request_termination(cluster->agent, task);
	}

	/* Its waited requests, before another frame's work can begin and wait for one. */
	if (asked)
		net_loader_client_abort_waited(cluster->client);

	wb_mutex_unlock(&cluster->lock);
}

/*
 * Ends a cluster no frame is to be in any more (the view's agent held, no
 * lock): its thread ends the pages of the frames it still has, and is
 * joined.
 */
static void
cluster_end(
	struct view_cluster *cluster)
{
	struct view_remotes *remotes;
	struct view_cluster **slot;
	size_t index;
	int finished;

	/* Told to end. */
	remotes = cluster->remotes;
	wb_mutex_lock(&cluster->lock);
	cluster->closing = 1;
	wb_mutex_unlock(&cluster->lock);
	cluster_wake(cluster, 1);

	/* Its task too, and one that began as that was asked, until its thread is over. */
	finished = !cluster->started;
	while (!finished) {
		cluster_terminate(cluster, NULL, 0);
		wb_mutex_lock(&cluster->lock);
		if (!cluster->finished)
			(void)wb_cond_wait_for(&cluster->over, &cluster->lock, CLUSTER_END_WAIT);
		finished = cluster->finished;
		wb_mutex_unlock(&cluster->lock);
	}
	if (cluster->started)
		wb_thread_join(&cluster->thread);

	/* Out of the list, then gone. */
	wb_mutex_lock(&remotes->lock);

	for (index = 0; index < remotes->clusters.count; index++) {
		slot = wb_vector_at(&remotes->clusters, index);
		if (*slot != cluster)
			continue;
		memmove(slot, slot + 1, (remotes->clusters.count - index - 1U) * sizeof(*slot));
		remotes->clusters.count--;
		break;
	}

	wb_mutex_unlock(&remotes->lock);
	cluster_free(cluster);
}

/* Lets go of the clusters whose last frame moved away and whose thread is over (the view's agent held, no lock). */
static void
cluster_reap(
	struct view_remotes *remotes)
{
	struct view_cluster *cluster;
	size_t index;
	int finished;

	/* Each, the list closing up over one that goes. */
	index = 0;
	while (index < remotes->clusters.count) {
		cluster = *(struct view_cluster **)wb_vector_at(&remotes->clusters, index);
		wb_mutex_lock(&cluster->lock);
		finished = cluster->finished;
		wb_mutex_unlock(&cluster->lock);
		if (finished)
			cluster_end(cluster);
		else
			index++;
	}
}

/* Frees a cluster without a thread (none started, or joined). */
static void
cluster_free(
	struct view_cluster *cluster)
{
	/* The requests its pages left that are kept alive go on on the view's client; then its client and what it holds. */
	if (cluster->left.first != NULL)
		view_take_left(cluster->remotes->view, &cluster->left);
	if (cluster->client != NULL)
		net_loader_client_close(cluster->client);
	page_script_left_release(&cluster->left);
	wb_vector_release(&cluster->members);
	wb_cond_destroy(&cluster->over);
	wb_cond_destroy(&cluster->changed);
	wb_mutex_destroy(&cluster->lock);
	free(cluster->origin);
	free(cluster);
}

/* A cluster's client has news, or a thread of a page's is done with some work (on that thread): the cluster's thread wakes. */
static void
cluster_notify(
	void *context)
{
	cluster_wake(context, 0);
}

/*
 * A cluster's thread: waits for its frames' inboxes, news or their next
 * timer, and runs their rounds, until it is told to end and has no frame;
 * their pages go on it.
 */
static void
cluster_run(
	void *argument)
{
	struct view_cluster *cluster;
	struct view_remote *remote;
	uint64_t deadline;
	uint64_t due;
	size_t count;
	size_t index;
	int unsettled;
	int stays;
	int closing;
	int later;
	int waits;
	int told;

	/* This thread is the cluster's: its requests' client, no runner (its pages are its own), and its heap's stack. */
	cluster = argument;
	cluster->stack_base = PORTABLE_FRAME_ADDRESS();
	bind_set_thread_runner(NULL);
	page_set_thread_client(cluster->client);
	deadline = UINT64_MAX;

	/* Round after round. */
	for (;;) {
		/* The wait: for an inbox, news or the end, at most until the next timer. */
		closing = cluster_wait(cluster, deadline);

		/* The frames that ended or moved go. */
		later = cluster_sort_members(cluster, &count);
		if (closing && count == 0)
			break;

		/* What waits in each frame's inbox, then the network's news. */
		for (index = 0; index < count; index++) {
			remote = cluster_turn(cluster, index);
			if (remote != NULL)
				remote_round_inbox(remote);
			cluster_settle_owed(cluster);
		}
		cluster_set_current(cluster, NULL, 0);
		cluster_dispatch(cluster);
		cluster_settle_owed(cluster);

		/* Each frame's timers and images, then each commits what changed (a frame's script may have changed another's document). */
		for (index = 0; index < count; index++) {
			remote = cluster_turn(cluster, index);
			if (remote != NULL)
				remote_round_page(remote);
			cluster_settle_owed(cluster);
		}
		for (index = 0; index < count; index++) {
			remote = cluster_turn(cluster, index);
			if (remote == NULL)
				continue;
			remote_commit(remote);
			remote->unsettled = cluster_unsettled(remote);

			/* What the text input is told of its field, after what was committed; without memory, again a while later. */
			told = remote_text_tell(remote);
			if (told != 0)
				later = 1;
		}
		cluster_settle_owed(cluster);
		cluster_set_current(cluster, NULL, 0);

		/* The C code that pinned slots has returned (a cluster without pages has no heap). */
		if (cluster->heap != NULL)
			vm_pin_round_end(cluster->heap->heap);

		/* The cells of the pages that went. */
		cluster_collect(cluster);

		/* The next timer of any, and whether an animation frame waits for a present. */
		deadline = later ? wb_os_monotonic_ns() + CLUSTER_RETRY_NS : UINT64_MAX;
		waits = 0;
		for (index = 0; index < count; index++) {
			remote = cluster_member(cluster, index);

			/* Another frame's script may have ended its load after its turn. */
			stays = remote_stays(remote);
			if (stays && remote->own != NULL && !remote->told)
				remote_loaded_check(remote);
			due = remote_deadline(remote);
			remote_over_note(remote);
			if (remote->over_due != 0 && remote->over_due < due)
				due = remote->over_due;

			/* Or an observer's listener, as another was laid out, changed it after its commit: it is committed again a frame's time later. */
			unsettled = cluster_unsettled(remote);
			if (unsettled && !remote->unsettled && wb_os_monotonic_ns() + REMOTE_FRAME_NS < due)
				due = wb_os_monotonic_ns() + REMOTE_FRAME_NS;
			if (remote->frame_tick_ns != 0 && remote->frame_tick_ns < due)
				due = remote->frame_tick_ns;
			if (due < deadline)
				deadline = due;
			remote->frame_waits = remote_frames_waiting(remote);
			if (remote->frame_waits)
				waits = 1;
		}
		cluster_publish(cluster, deadline, waits);

		/* A collection that is due later wakes the thread too, which no settle waits for. */
		if (cluster->collect_ns != 0 && cluster->collect_ns < deadline)
			deadline = cluster->collect_ns;
	}

	/* Its thread is over, for the holder of the view's agent to join. */
	wb_mutex_lock(&cluster->lock);
	cluster->finished = 1;
	wb_cond_signal(&cluster->over);
	wb_mutex_unlock(&cluster->lock);
}

/* Waits for a cluster's work, at most until a time on the monotonic clock, and begins the round (a settle sees it under way): whether the cluster is to end. */
static int
cluster_wait(
	struct view_cluster *cluster,
	uint64_t deadline)
{
	uint64_t now;
	uint64_t wait;
	int closing;

	/* The wait, under the lock. */
	wb_mutex_lock(&cluster->lock);

	while (!cluster->rung) {
		now = wb_os_monotonic_ns();
		if (deadline != UINT64_MAX && now >= deadline)
			break;
		wait = REMOTE_WAIT_MAX;
		if (deadline != UINT64_MAX && (deadline - now + 999999ULL) / 1000000ULL < wait)
			wait = (deadline - now + 999999ULL) / 1000000ULL;
		(void)wb_cond_wait_for(&cluster->changed, &cluster->lock, (uint32_t)wait);
	}

	/* The round has begun: what comes from now on is for the next. */
	cluster->rung = 0;
	cluster->queued = 0;
	cluster->working = 1;
	closing = cluster->closing;

	wb_mutex_unlock(&cluster->lock);
	return closing;
}

/*
 * Ends the pages of a cluster's frames that ended or moved to another, and
 * lets go of the first and hands over the others (on the cluster's thread).
 * *count is the frames that stay.  Reports whether one could not be handed
 * over for want of memory (it stays, without a page, for the next round).
 */
static int
cluster_sort_members(
	struct view_cluster *cluster,
	size_t *count)
{
	struct view_remotes *remotes;
	struct view_remote *remote;
	struct view_cluster *target;
	struct remote_entry *entry;
	struct view_remote **slot;
	size_t index;
	size_t at;
	int ending;
	int leaves;
	int later;
	int error;

	/* Each member; the list grows at its end meanwhile, and only this thread shortens it. */
	remotes = cluster->remotes;
	later = 0;
	index = 0;
	for (;;) {
		remote = cluster_member(cluster, index);
		if (remote == NULL)
			break;

		/* What became of it. */
		wb_mutex_lock(&remotes->lock);

		ending = portable_atomic_load(&remote->ending, PORTABLE_ACQUIRE);
		leaves = ending || remote->cluster != cluster;

		wb_mutex_unlock(&remotes->lock);
		if (!leaves) {
			index++;
			continue;
		}

		/* Its page, whose listeners have a bound. */
		if (remote->own != NULL) {
			cluster_set_current(cluster, remote, 1);
			remote_leave_page(remote, 1);
			cluster_note_hears(cluster);
		}
		cluster_set_current(cluster, NULL, 0);

		/* To the cluster it is to be in now, whose thread has it from then on (it may have ended, moved on or come back meanwhile). */
		error = 0;
		wb_mutex_lock(&remotes->lock);

		ending = portable_atomic_load(&remote->ending, PORTABLE_ACQUIRE);
		target = remote->cluster;
		leaves = ending || target != cluster;
		if (leaves && !ending) {
			wb_mutex_lock(&target->lock);
			error = wb_vector_push(&target->members, &remote);
			wb_mutex_unlock(&target->lock);
			if (error == 0)
				remote->home = target;
		}
		if (leaves && error == 0) {
			wb_mutex_lock(&cluster->lock);
			slot = wb_vector_at(&cluster->members, index);
			memmove(slot, slot + 1, (cluster->members.count - index - 1U) * sizeof(*slot));
			cluster->members.count--;
			wb_mutex_unlock(&cluster->lock);
		}
		if (leaves && !ending && error == 0)
			cluster_wake(target, 1);

		wb_mutex_unlock(&remotes->lock);

		/* One that stays, for now or for good. */
		if (!leaves || error != 0) {
			if (error != 0)
				later = 1;
			index++;
			continue;
		}

		/* An ended one's entries nobody reads go, and the cluster's hold on it. */
		if (ending) {
			remote_paste_discard(remote);
			for (at = 0; at < remote->inbox.count; at++) {
				entry = wb_vector_at(&remote->inbox, at);
				remote_entry_discard(remotes, entry);
			}
			wb_vector_clear(&remote->inbox);
			remote_release(remote);
		}
	}

	/* The frames that stay. */
	*count = index;
	return later;
}

/* Reports a cluster's member (on its thread), or NULL past the last. */
static struct view_remote *
cluster_member(
	struct view_cluster *cluster,
	size_t index)
{
	struct view_remote *remote;

	/* Under the lock: another thread may add one, which moves the table. */
	remote = NULL;
	wb_mutex_lock(&cluster->lock);

	if (index < cluster->members.count)
		remote = *(struct view_remote **)wb_vector_at(&cluster->members, index);

	wb_mutex_unlock(&cluster->lock);
	return remote;
}

/* Begins the work of a cluster's member in its round (on its thread): the member, or NULL when it ended or is to move, which has no more but the end of its page. */
static struct view_remote *
cluster_turn(
	struct view_cluster *cluster,
	size_t index)
{
	struct view_remote *remote;
	int stays;

	/* Noted first: an end that is told after the look below finds the frame's work here. */
	remote = cluster_member(cluster, index);
	cluster_set_current(cluster, remote, 0);
	stays = remote_stays(remote);
	if (!stays)
		return NULL;

	/* Succeeded: the frame's work may run. */
	return remote;
}

/* Notes the frame a cluster's thread works for (NULL: none), and whether that is the end of the frame's page. */
static void
cluster_set_current(
	struct view_cluster *cluster,
	struct view_remote *remote,
	int unloading)
{
	wb_mutex_lock(&cluster->lock);

	cluster->current = remote;
	cluster->unloading = unloading;

	wb_mutex_unlock(&cluster->lock);
}

/* Has a cluster's thread run another round after the one under way (on that thread). */
static void
cluster_ring(
	struct view_cluster *cluster)
{
	wb_mutex_lock(&cluster->lock);

	cluster->rung = 1;

	wb_mutex_unlock(&cluster->lock);
}

/*
 * Tells the view's agent which frames of a cluster have something that hears
 * beforeunload (on the cluster's thread, no lock).
 */
static void
cluster_note_hears(
	struct view_cluster *cluster)
{
	struct view_remote *remote;
	size_t index;
	int hears;

	/* Each member's, written when it changed. */
	for (index = 0;; index++) {
		remote = cluster_member(cluster, index);
		if (remote == NULL)
			break;
		hears = remote->own != NULL && bind_windows_hear_unload(remote->own->windows);
		if (hears == remote->hears_unload)
			continue;
		wb_mutex_lock(&cluster->remotes->lock);
		remote->hears_unload = hears;
		wb_mutex_unlock(&cluster->remotes->lock);
	}
}

/*
 * Runs what the scripts of a member's turn left ready in the pages of a
 * cluster (on its thread, no task under way): each page's as a turn and a
 * task of its frame's, so that the end of the frame whose script left it
 * does not end it, and the end of its own frame does.
 */
static void
cluster_settle_owed(
	struct view_cluster *cluster)
{
	struct view_remote *remote;
	struct vm_agent *agent;
	size_t index;
	int again;

	/* Nothing was left. */
	if (cluster->heap == NULL || !cluster->heap->owed)
		return;

	/* The clocks as they are now, for the first of them. */
	agent = vm_heap_agent(cluster->heap->heap);
	cluster_advance_time(cluster);
	again = 0;

	/* Each member's. */
	for (index = 0;; index++) {
		remote = cluster_member(cluster, index);
		if (remote == NULL)
			break;

		/* One that ended or is to move, or shows no document, runs nothing more. */
		remote = cluster_turn(cluster, index);
		if (remote == NULL || remote->own == NULL || remote->own->window == NULL)
			continue;

		/* The page's work, as a task of its own; a script's end in it sets owed again. */
		cluster->heap->owed = 0;
		vm_agent_task_begin(agent);
		(void)page_checkpoint(remote->own);
		vm_agent_task_end(agent);

		/* A script ran, which took its time and may have left work in any of the pages in turn. */
		if (cluster->heap->owed) {
			cluster_advance_time(cluster);
			again = 1;
		}
	}
	cluster_set_current(cluster, NULL, 0);

	/* What those left is run in the next round, which begins at once. */
	cluster->heap->owed = again;
	if (again)
		cluster_ring(cluster);
}

/* Tells whether a frame's page needs a layout or a paint (on its cluster's thread). */
static int
cluster_unsettled(
	const struct view_remote *remote)
{
	if (remote->own == NULL || remote->own->background)
		return 0;
	return page_needs_layout(remote->own) || page_needs_paint(remote->own);
}

/* Moves the clock of each page of a cluster to now (on its thread): a task of one may reach the others. */
static void
cluster_advance_time(
	struct view_cluster *cluster)
{
	struct view_remote *remote;
	size_t index;

	for (index = 0;; index++) {
		remote = cluster_member(cluster, index);
		if (remote == NULL)
			break;
		if (remote->own != NULL)
			page_advance_time(remote->own, remote_time(remote));
	}
}

/* Runs the callbacks of a cluster's requests, as one task of its agent (on its thread). */
static void
cluster_dispatch(
	struct view_cluster *cluster)
{
	struct vm_agent *agent;
	int reached;

	/* Without a page nobody asked for anything. */
	if (cluster->heap == NULL)
		return;

	/* The news, for a bounded time; the rest is the next round's. */
	agent = vm_heap_agent(cluster->heap->heap);
	vm_agent_task_begin(agent);
	cluster_advance_time(cluster);
	reached = net_loader_client_dispatch_until(cluster->client, wb_os_monotonic_ns() + REMOTE_DISPATCH_NS);
	if (reached)
		cluster_ring(cluster);
	vm_agent_task_end(agent);
}

/*
 * Ends a cluster's round: writes what a settle reads (its next work's time
 * and its requests), and has a settle that waited for the round look again.
 */
static void
cluster_publish(
	struct view_cluster *cluster,
	uint64_t deadline,
	int waits)
{
	struct view_remotes *remotes;
	struct view_remote *remote;
	uint64_t settle_ns;
	uint64_t now;
	size_t requests;
	size_t index;
	int compiling;
	int watched;

	/* An animation frame that waits for a present: the present wakes the thread, and a settle sees work within a frame. */
	settle_ns = deadline;
	if (waits) {
		now = wb_os_monotonic_ns() + REMOTE_FRAME_NS;
		if (now < settle_ns)
			settle_ns = now;
	}

	/*
	 * The frames' lock is held too, so that a present the round did not take, which came while no animation frame
	 * waited (no one was woken), starts the next round now.
	 */
	cluster_note_hears(cluster);
	remotes = cluster->remotes;
	requests = net_loader_client_pending(cluster->client);
	wb_mutex_lock(&remotes->lock);
	wb_mutex_lock(&cluster->lock);

	cluster->working = 0;
	cluster->frame_waits = waits;
	for (index = 0; index < cluster->members.count; index++) {
		remote = *(struct view_remote **)wb_vector_at(&cluster->members, index);
		if (remote->frame_waits && remotes->presents != remote->presents_seen)
			cluster->rung = 1;

		/* A script that came and is being prepared is waited for as its request was, and so is a promise of WebGPU. */
		if (remote->own != NULL && (page_scripts_preparing(remote->own) || bind_webgpu_busy(remote->own)))
			requests++;

		/* So is a module that compiles. */
		compiling = 0;
		if (remote->own != NULL)
			compiling = bind_wasm_busy(remote->own);
		if (compiling)
			requests++;
	}
	cluster->due_ns = settle_ns;
	cluster->requests = requests;
	watched = cluster->watched;
	cluster->watched = 0;

	wb_mutex_unlock(&cluster->lock);

	/* The settle looks again. */
	if (watched)
		view_frames_ring(remotes->frames, NULL);

	wb_mutex_unlock(&remotes->lock);
}

/* Makes the page of a cluster's frame in the cluster's heap, made with its first page (on its thread). */
static int
cluster_make_page(
	struct view_cluster *cluster,
	struct view_remote *remote,
	int width,
	int height,
	float zoom,
	int screen_width,
	int screen_height,
	struct page **page)
{
	int dark;
	int error;

	/* The heap, whose agent is published for the question of a page that does not answer. */
	if (cluster->heap == NULL) {
		error = page_heap_create(&cluster->heap, cluster->stack_base);
		if (error != 0)
			return error;
		wb_mutex_lock(&cluster->lock);
		cluster->agent = vm_heap_agent(cluster->heap->heap);
		wb_mutex_unlock(&cluster->lock);
	}

	/* The color scheme, which the frame's parent changes. */
	wb_mutex_lock(&cluster->remotes->lock);

	dark = remote->dark;

	wb_mutex_unlock(&cluster->remotes->lock);

	/* The page in it. */
	error = view_make_remote_page(cluster->remotes->view, cluster->stack_base, width, height, zoom, dark, screen_width, screen_height, cluster->heap, page);
	if (error != 0) {
		cluster_drop_heap(cluster);
		return error;
	}

	/* What its windows leave behind is the cluster's. */
	page_set_script_left(*page, &cluster->left);

	/* Succeeded: the page is empty. */
	return 0;
}

/* Destroys a page of a cluster's (on its thread), and the heap with its last page. */
static void
cluster_drop_page(
	struct view_cluster *cluster,
	struct page *page)
{
	uint64_t now;

	/* The page; what nothing of the other pages holds of its documents goes at the round's end, or later when collections take long. */
	page_destroy(page);
	if (cluster->collect_ns == 0) {
		now = wb_os_monotonic_ns();
		cluster->collect_ns = now > cluster->collected_ns ? now : cluster->collected_ns;
	}

	/* The heap with the last page. */
	cluster_drop_heap(cluster);
}

/* Collects a cluster's heap when that is due for the pages that went (at a round's end, on its thread, no task under way). */
static void
cluster_collect(
	struct view_cluster *cluster)
{
	struct vm_cover cover;
	uint64_t started;
	uint64_t ended;

	/* Not due, or the heap went too. */
	started = wb_os_monotonic_ns();
	if (cluster->collect_ns == 0 || started < cluster->collect_ns)
		return;
	cluster->collect_ns = 0;
	if (cluster->heap == NULL)
		return;

	/* The collection runs between tasks with a cover so dead fixed cells are freed. */
	cover = vm_cover_task_begin(cluster->heap->heap);
	vm_heap_collect_covered(cluster->heap->heap, cover);
	vm_cover_task_end(cluster->heap->heap, cover);
	ended = wb_os_monotonic_ns();
	cluster->collected_ns = ended + (ended - started) * CLUSTER_COLLECT_SHARE;
}

/* Destroys a cluster's heap when no page lives in it (on its thread). */
static void
cluster_drop_heap(
	struct view_cluster *cluster)
{
	/* A page of another frame keeps it. */
	if (cluster->heap->pages.count != 0)
		return;

	/* The agent is asked nothing from then on. */
	wb_mutex_lock(&cluster->lock);
	cluster->agent = NULL;
	wb_mutex_unlock(&cluster->lock);
	page_heap_destroy(cluster->heap);
	cluster->heap = NULL;
	cluster->collect_ns = 0;
}

/*
 * Fires pagehide, visibilitychange (hidden) and unload at the page a frame
 * shows, and at the pages of the frames inside it, as the page is left (on
 * its thread), with PAGE_UNLOAD_MS for the listeners, after which they
 * are stopped; a page whose script was stopped hears nothing.  When the
 * frame leaves its cluster too (gone), the synchronous requests of its page
 * and of the others its listeners reach fail at once.
 */
static void
remote_unload(
	struct view_remote *remote,
	int gone)
{
	struct page_heap *shared;
	struct vm_agent *agent;
	int stopped;

	/* A page without a window, or one whose task was stopped, runs no more script. */
	if (remote->own->window == NULL)
		return;
	stopped = bind_window_was_terminated(remote->own->window);
	if (stopped)
		return;

	/* A frame that goes is not waited for: no synchronous request, of its page or through another of the agent. */
	shared = remote->own->shared;
	if (gone) {
		remote->own->closing = 1;
		shared->leaving = 1;
	}

	/* One task, its deadline set inside it (the task's beginning clears one set before). */
	agent = vm_heap_agent(remote->own->heap);
	vm_agent_task_begin(agent);
	cluster_advance_time(remote->home);
	vm_agent_set_deadline(agent, PAGE_UNLOAD_MS);
	(void)page_unload(remote->own);
	vm_agent_clear_deadline(agent);
	vm_agent_task_end(agent);

	/* The pages that stay make their requests again. */
	shared->leaving = 0;
}

/*
 * Tells, on a frame's thread, whether the round of its page's timers
 * should end now: an entry waits in an inbox of its cluster, a frame ends, an
 * animation frame's chance came (a present of the drawing, or its time
 * when the page had nothing new to draw), or the page changed and the
 * drawing presented since the frame's last commit (the change is
 * committed at the round's end).
 */
static int
remote_yield(
	void *context)
{
	struct view_remote *remote;
	struct view_cluster *cluster;
	uint64_t presents;
	int wanted;
	int due;

	/* An entry for any frame of the cluster, or one of them ended or moved, under the cluster's lock (the frame is this thread's: its home stays). */
	remote = context;
	cluster = remote->home;
	wb_mutex_lock(&cluster->lock);

	wanted = cluster->queued || cluster->closing;

	/* What the scripts left in the other pages of the agent, when it has others (a page alone runs its own at its checkpoint). */
	if (cluster->heap != NULL && cluster->heap->pages.count > 1U && cluster->heap->owed)
		wanted = 1;

	wb_mutex_unlock(&cluster->lock);
	if (wanted || remote->own == NULL)
		return wanted;

	/* A view that is not seen draws nothing: no frame's chance or change ends the round. */
	if (remote->own->background)
		return 0;

	/* An animation frame whose chance came. */
	presents = remote_presents(remote);
	due = presents != remote->presents_seen || (remote->frame_tick_ns != 0 && wb_os_monotonic_ns() >= remote->frame_tick_ns);
	if (due && remote_frames_waiting(remote))
		return 1;

	/* A change the drawing is ready for. */
	if (presents != remote->presents_committed && (page_needs_layout(remote->own) || page_needs_paint(remote->own)))
		return 1;

	/* The round goes on. */
	return 0;
}

/*
 * Tells, on a frame's thread, whether an animation frame of its page waits
 * for a present: of the page's window, or of a window of a frame inside
 * it that runs on the thread (its count is the page's).
 */
static int
remote_frames_waiting(
	struct view_remote *remote)
{
	/* No page has no animation frames. */
	if (remote->own == NULL)
		return 0;

	/* The page's timers, then those of the frames it holds. */
	if (bind_frames_waiting(remote->own->window))
		return 1;
	return page_frames_waiting(remote->own);
}

/* Reports how many frames the view's drawing presented (any thread). */
static uint64_t
remote_presents(
	struct view_remote *remote)
{
	uint64_t presents;

	/* The count, under the frames' lock. */
	wb_mutex_lock(&remote->remotes->lock);

	presents = remote->remotes->presents;

	wb_mutex_unlock(&remote->remotes->lock);

	/* The count. */
	return presents;
}

/*
 * The first part of a frame's round, each entry of its inbox a task of its
 * page's agent: the responses to show, the messages and the inputs.
 */
static void
remote_round_inbox(
	struct view_remote *remote)
{
	struct remote_entry *entry;
	struct bind_remote_source source;
	struct view_cluster *cluster;
	struct wb_vector taken;
	struct vm_agent *agent;
	size_t index;
	int64_t now_us;
	int shown;
	int stays;
	int holds;
	int is_press;
	int held_ok;
	int dropped;
	int matched;

	/* Takes the entries, unless the frame moved to another cluster, whose they are then. */
	cluster = remote->home;
	wb_vector_init(&taken, sizeof(struct remote_entry));
	wb_mutex_lock(&remote->lock);

	if (remote->cluster == cluster) {
		taken = remote->inbox;
		wb_vector_init(&remote->inbox, sizeof(struct remote_entry));
	}

	wb_mutex_unlock(&remote->lock);

	/* The entries in turn (each response makes the page anew; the others go to the page shown then). */
	shown = 0;
	for (index = 0; index < taken.count; index++) {
		entry = wb_vector_at(&taken, index);

		/* Shows a response, unless it is for a cluster the frame did not stay in. */
		stays = remote_stays(remote);
		if (stays && entry->kind == REMOTE_ENTRY_LOAD && entry->cluster == cluster->number) {
			remote_show(remote, entry);
			shown = 1;
		}

		/* Whether the frame has the focus, which the document it shows next is told too when none is shown now. */
		if (entry->kind == REMOTE_ENTRY_FOCUS) {
			remote->held = entry->held;
			remote->focused = entry->focused;
			remote->text_mode = entry->text_mode;
		}

		/*
		 * Drops an entry of a frame that ended or is to move, or without a document, the response that was just
		 * shown, and a move to a fragment meant for a cluster the frame has left.
		 */
		if (!stays || remote->own == NULL || entry->kind == REMOTE_ENTRY_LOAD ||
		    (entry->kind == REMOTE_ENTRY_FRAGMENT && entry->cluster != cluster->number)) {
			if (entry->kind == REMOTE_ENTRY_TEXT)
				remote->text_done = entry->serial;
			is_press = remote_entry_is_press(entry);
			if (stays && remote->own == NULL && is_press)
				remote_focus_decline(remote, entry->serial);
			if (entry->kind == REMOTE_ENTRY_BEFOREUNLOAD)
				remote_unload_answer(remote, entry->serial);
			remote_entry_discard(remote->remotes, entry);
			continue;
		}

		/* Holds user input entries in order while a paste waits for the program's answer. */
		holds = remote_paste_holds(entry);
		if (remote->paste_serial != 0 && holds) {
			dropped = 0;
			held_ok = remote_paste_hold_entry(remote, entry, &dropped);
			if (held_ok || dropped)
				continue;
		}

		/* Completes a waiting paste with the program's answer, then drains held inputs in order. */
		if (entry->kind == REMOTE_ENTRY_CLIPBOARD) {
			matched = remote_paste_answer(remote, entry);
			remote_entry_free(entry);
			if (matched) {
				cluster_settle_owed(cluster);
				cluster_set_current(cluster, remote, 0);
				remote_paste_drain(remote);
			}
			continue;
		}

		/* Advances text_done only when a text entry actually runs rather than when it is held. */
		if (entry->kind == REMOTE_ENTRY_TEXT)
			remote->text_done = entry->serial;

		/* The clocks first: the entry's events and callbacks read them. */
		cluster_advance_time(cluster);

		/* Runs the entry as one task of the frame's agent. */
		agent = vm_heap_agent(remote->own->heap);
		vm_agent_task_begin(agent);
		if (entry->kind == REMOTE_ENTRY_MESSAGE) {
			memset(&source, 0, sizeof(source));
			source.kind = entry->source;
			source.number = entry->source_number;
			source.via = entry->source_via;
			(void)bind_remote_deliver(remote->own->window, &entry->tape, entry->origin, entry->target, &source);
		} else if (entry->kind == REMOTE_ENTRY_PORT) {
			remote_round_port(remote, entry);
		} else if (entry->kind == REMOTE_ENTRY_BEFOREUNLOAD) {
			remote_before_unload_run(remote, agent);
		} else if (entry->kind == REMOTE_ENTRY_TRAVERSE) {
			(void)bind_joint_traverse_own(remote->own->window, entry->handle);
		} else if (entry->kind == REMOTE_ENTRY_FRAGMENT) {
			remote_fragment_run(remote, entry);
		} else if (entry->kind == REMOTE_ENTRY_AUTHENTICATOR) {
			remote_authenticator_deliver(remote, entry);
		} else if (entry->kind == REMOTE_ENTRY_FOCUS) {
			remote_focus_set(remote, entry);
		} else if (entry->kind == REMOTE_ENTRY_TEXT) {
			remote_text(remote, entry);
		} else if (entry->kind == REMOTE_ENTRY_FULLSCREEN) {
			bind_window_set_fullscreen(remote->own->window, entry->fullscreen);
		} else {
			remote_input(remote, entry);
		}
		vm_agent_task_end(agent);
		if (entry->kind == REMOTE_ENTRY_BEFOREUNLOAD)
			remote_unload_answer(remote, entry->serial);
		remote_entry_free(entry);

		/* What it left in the pages of the agent, before the frame's next entry; then the turn is the frame's again. */
		cluster_settle_owed(cluster);
		cluster_set_current(cluster, remote, 0);
	}

	/* Releases the table of the entries taken. */
	wb_vector_release(&taken);

	/* Drops a waiting paste whose fallback deadline elapsed without an answer, then flushes held inputs. */
	stays = remote_stays(remote);
	if (stays && remote->own != NULL && remote->paste_serial != 0) {
		now_us = wb_stats_now_us();
		if (now_us >= remote->paste_due_us) {
			remote->paste_lost = 1;
			remote_paste_drop(remote);
			remote_paste_drain(remote);
		}
	}
	if (!shown)
		return;

	/* The end of the load of a document just shown is told before the turns of the others, which may be long. */
	stays = remote_stays(remote);
	if (stays && remote->own != NULL)
		remote_loaded_check(remote);
}

/* Tells, on a frame's thread, whether the frame is to go on in the cluster that has it: it did not end, and shows no document of another cluster's next. */
static int
remote_stays(
	struct view_remote *remote)
{
	int stays;

	/* Both are told under the frames' lock. */
	wb_mutex_lock(&remote->remotes->lock);

	stays = !remote->ending && remote->cluster == remote->home;

	wb_mutex_unlock(&remote->remotes->lock);
	return stays;
}

/*
 * The second part of a frame's round, after its cluster's requests'
 * callbacks, one task of its page's agent: its timers, images and media;
 * then the navigation its script asked for, the end of its load.
 */
static void
remote_round_page(
	struct view_remote *remote)
{
	struct view_cluster *cluster;
	struct vm_agent *agent;
	struct vm_cover cover;
	uint64_t presents;
	uint64_t now;
	int error;
	int ran;
	int hidden;
	int dark;
	int fullscreen;

	/* Nothing for a frame that shows no document. */
	if (remote->own == NULL)
		return;
	cluster = remote->home;

	/* Whether the view is seen, the color scheme and the display mode, as the program last told them. */
	wb_mutex_lock(&remote->remotes->lock);

	hidden = remote->hidden;
	dark = remote->dark;
	fullscreen = remote->window_fullscreen;

	wb_mutex_unlock(&remote->remotes->lock);

	/* A present since the last round, or the time of an animation frame of a page that had nothing new to draw: the animation frames asked for before it are due. */
	presents = remote_presents(remote);
	now = wb_os_monotonic_ns();
	if (presents != remote->presents_seen || (remote->frame_tick_ns != 0 && now >= remote->frame_tick_ns)) {
		remote->presents_seen = presents;
		remote->frame_tick_ns = 0;
		page_frame_presented(remote->own);
	}

	/* The timers and the images, as one task. */
	agent = vm_heap_agent(remote->own->heap);
	vm_agent_task_begin(agent);
	cluster_advance_time(cluster);

	/* The document hears that it is no longer seen, or is seen again (an error of its listeners is not the round's). */
	(void)page_set_visible(remote->own, !hidden);

	/* Another color scheme or display mode: the media queries of the page and of the frames inside it. */
	if (dark != remote->own->dark)
		page_set_color_scheme(remote->own, dark);
	if (fullscreen != remote->own->window_fullscreen)
		page_set_window_fullscreen(remote->own, fullscreen);

	/* What of the frame is shown moved. */
	remote_seen_give(remote, remote->own, 1);
	remote_layers_give(remote, remote->own, 1);

	/*
	 * The rendering updates an animation frame's chance made due, of the page's window and of the frames inside
	 * it on the thread, come first, and the round ends with them (committed before the timers, which the next
	 * round runs).  A round after one that did so runs the timers
	 * and images first, so that presents coming as fast as the commits do not keep them from running.
	 */
	ran = 0;
	if (!remote->frame_ran) {
		cover = vm_cover_task_begin(remote->own->heap);
		(void)bind_run_presented_frame_covered(cover, remote->own->window, &ran);
		vm_cover_task_end(remote->own->heap, cover);
	}
	remote->frame_ran = ran;
	if (ran) {
		cluster_ring(cluster);
	} else {
		/* Brings the page's time up to the frame's. */
		paint_scene_spare_sweep(remote->scene);
		error = page_set_time(remote->own, remote_time(remote));
		if (error == 0)
			error = page_images_checkpoint(remote->own);
		(void)error;

		/* The media's engines: their states and the pictures due; the news of the audio contexts; the WebGL contexts let go; and WebGPU's answers. */
		page_media_process(remote->own);
		bind_web_audio_process(remote->own);
		bind_webgl_process(remote->own->heap);
		bind_wasm_process(remote->own);
		bind_webgpu_process(remote->own->heap);
	}

	/* What a layout or a scroll brought under the mouse hears of it. */
	remote_over_settle(remote);

	/* A composition a script ended is over now, not at the next text: the text input is told of it once. */
	(void)page_compose_settle(remote->own);
	vm_agent_task_end(agent);

	/* What the round left for the parent's agent. */
	remote_script_fullscreen(remote);
	remote_script_navigation(remote);
	remote_loaded_check(remote);
}

/*
 * Notes, as a round ends, a layout or a scroll of a frame's page since the last one: what it brought under a mouse that
 * did not move is told of it a frame's time after a layout, or once a scroll has rested (as the view does for its page).
 */
static void
remote_over_note(
	struct view_remote *remote)
{
	const struct page *page;
	uint64_t now;

	/* No mouse over the frame, or no page under it. */
	page = remote->own;
	if (page == NULL || !remote->over_inside) {
		remote->over_due = 0;
		return;
	}

	/* A scroll of the page or of a scroller in it puts it off; a layout does not. */
	now = wb_os_monotonic_ns();
	if (page->scroll_y != remote->over_scroll_y || page->scroll_shown_due > remote->over_shown_due)
		remote->over_due = now + REMOTE_OVER_REST_NS;
	else if (page->layout_serial != remote->over_layout && remote->over_due == 0)
		remote->over_due = now + REMOTE_FRAME_NS;
	remote->over_scroll_y = page->scroll_y;
	remote->over_shown_due = page->scroll_shown_due;
	remote->over_layout = page->layout_serial;
}

/* Tells the page of a frame, in the task begun, of the mouse that stayed while something else came under it, once that is due. */
static void
remote_over_settle(
	struct view_remote *remote)
{
	struct page_pointer pointer;
	int canceled;

	/* Not yet, or a button is held, or an open picker has the mouse. */
	if (remote->over_due == 0 || wb_os_monotonic_ns() < remote->over_due)
		return;
	remote->over_due = 0;
	if (!remote->over_inside || remote->press_button != -1 || remote->over_pointer.buttons != 0U || page_picker_shown(remote->own))
		return;

	/* The element at the place as the page is laid out now. */
	pointer = remote->over_pointer;
	remote_pointer_place(remote->own, &pointer);
	(void)page_pointer_mouse(remote->own, PAGE_POINTER_OVER, &pointer, &canceled);
}

/*
 * Shows a response in a frame (on its thread): the page shown is left
 * (pagehide and unload) and goes, and a new one, whose window reaches its
 * parent and top through the frame, loads the response.
 */
static void
remote_show(
	struct view_remote *remote,
	struct remote_entry *entry)
{
	struct view_remotes *remotes;
	struct view_cluster *cluster;
	struct page *made;
	struct vm_agent *agent;
	float zoom;
	int width;
	int height;
	int screen_width;
	int screen_height;
	int parent_is_top;
	int hidden;
	int fullscreen;
	int error;

	/* The page shown is left for good. */
	remotes = remote->remotes;
	cluster = remote->home;
	if (remote->own != NULL)
		remote_leave_page(remote, 0);
	remote_paste_discard(remote);

	/* The focus the frame has in its new agent, whether or not the page can be made. */
	if (entry->moved) {
		remote->held = entry->held;
		remote->focused = entry->focused;
		remote->text_mode = entry->text_mode;
	}

	/* The size and the relatives its parent gives. */
	wb_mutex_lock(&remotes->lock);

	zoom = remote->zoom > 0.0f ? remote->zoom : 1.0f;
	width = remote->width > 0 ? remote->width : (int)(REMOTE_DEFAULT_WIDTH * zoom + 0.5f);
	height = remote->height > 0 ? remote->height : (int)(REMOTE_DEFAULT_HEIGHT * zoom + 0.5f);
	parent_is_top = remote->parent_is_top;
	screen_width = remote->screen_width;
	screen_height = remote->screen_height;
	hidden = remote->hidden;
	fullscreen = remote->window_fullscreen;
	remote->sized = 0;

	wb_mutex_unlock(&remotes->lock);

	/* The new page, in the cluster's heap. */
	error = cluster_make_page(cluster, remote, width, height, zoom, screen_width, screen_height, &made);
	if (error != 0)
		return;

	/* A view that is not seen makes its pages hidden from their first script. */
	if (hidden)
		page_start_hidden(made);

	/* Its display-mode queries know the window's full screen from the first script too. */
	page_set_window_fullscreen(made, fullscreen);

	/* Its rounds of timers end early when an entry waits in its inbox (an input, a message), or for its animation frames and its changes. */
	page_set_yield(made, remote_yield, remote);

	/* Its authenticators are the program's, reached through the frame. */
	page_set_authenticator(made, &remote_authenticator_calls, remote);

	/* Its clipboard writes go to the view's clipboard through the frame. */
	page_set_clipboard(made, &remote_clipboard_host, remote);

	/* So does the selected text its pointer drags out, when the program takes drags. */
	if (remote->remotes->has_drag_text)
		page_set_drag_text(made, remote_drag_text, remote);

	/* Work its own threads are done with (a decoded picture) wakes this frame's thread, which the loader's own client is not. */
	page_set_wake(made, cluster_notify, cluster);

	/* Its animation frames wait for the presents of the view's drawing; the drawing is ready for its first frame. */
	page_set_frames_presented(made, 1);
	remote->presents_seen = remote_presents(remote);
	remote->presents_committed = remote->presents_seen - 1U;
	remote->frame_tick_ns = 0;
	remote->frame_ran = 0;

	/* The documents that embed the frame, which its iframes may not name again. */
	if (entry->ancestor_urls_length != 0) {
		error = wb_buffer_append(&made->embedder_urls, entry->ancestor_urls, entry->ancestor_urls_length);
		if (error != 0) {
			cluster_drop_page(cluster, made);
			return;
		}
	}
	if (entry->ancestor_origins_length != 0) {
		error = wb_buffer_append(&made->embedder_origins, entry->ancestor_origins, entry->ancestor_origins_length);
		if (error != 0) {
			cluster_drop_page(cluster, made);
			return;
		}
	}
	if (remote->tally != NULL)
		page_set_frame_tally(made, remote->tally);
	bind_window_set_remote(made->window, &remote_child_calls, remote, 1, parent_is_top);
	error = bind_window_set_worker(made->window, &view_worker_window_calls, remotes->workers);
	if (error != 0) {
		cluster_drop_page(cluster, made);
		return;
	}
	error = bind_window_set_embedder_origins(made->window, (const char *)made->embedder_origins.data, made->embedder_origins.length);
	if (error != 0) {
		cluster_drop_page(cluster, made);
		return;
	}
	error = bind_window_set_ancestor_list(made->window, entry->ancestor_list, entry->ancestor_list_length);
	if (error != 0) {
		cluster_drop_page(cluster, made);
		return;
	}
	remote_seen_give(remote, made, 0);
	remote_layers_give(remote, made, 0);
	remote->own = made;
	remote->documents++;
	remote->told = 0;
	remote->epoch_ns = wb_os_monotonic_ns();
	page_advance_time(made, 0.0);
	remote->laid_width = 0;
	remote->laid_height = 0;
	remote->laid_zoom = zoom;
	remote->laid_screen_width = screen_width;
	remote->laid_screen_height = screen_height;
	remote->press_button = -1;

	/* The focus the frame has, which the document's scripts may take, and what the keys type. */
	(void)page_window_focus(made, remote->held && remote->focused);
	page_text_mode(made, remote->text_mode);
	made->focus_claim = remote_focus_claim;
	made->focus_claim_context = remote;

	/* The document, its scripts run (one asked to end is no error). */
	agent = vm_heap_agent(made->heap);
	vm_agent_task_begin(agent);
	if (entry->name != NULL && entry->name[0] != '\0')
		(void)bind_window_set_target_name(made->window, entry->name, strlen(entry->name));

	/* What the parent's document decides for this one: its features, and whether it is in a secure context. */
	made->window->permissions = entry->permissions;
	error = 0;
	if (entry->insecure)
		error = bind_window_set_insecure(made->window);

	/* The Content-Security-Policies of its response's headers, before its first script runs. */
	if (error == 0)
		error = page_policy_install(made->window, entry->status, entry->headers, entry->headers_length, entry->url);
	if (error == 0)
		error = page_set_referrer(made, entry->referrer, entry->referrer_policy, entry->url);

	/* The frame's history, which the document takes as it is made (its URL and origin are the response's). */
	if (error == 0)
		error = page_note_location(made, entry->url);
	if (error == 0)
		error = bind_session_attach(made->window, remote->session);
	if (error == 0)
		bind_session_set_posted(made->window, entry->posted);
	if (error == 0)
		error = page_load_bytes(made, entry->body, entry->length, entry->url, entry->mime, entry->mime_length);
	vm_agent_task_end(agent);
	(void)error;
}

/* Leaves the page a frame shows for good (on its cluster's thread), for another document in the cluster or, with gone set, as the frame leaves it: pagehide and unload, then it goes. */
static void
remote_leave_page(
	struct view_remote *remote,
	int gone)
{
	/* Discards any pending paste and its held inputs for the page being left. */
	remote_paste_discard(remote);

	/* A document that held or asked for full screen gives it up. */
	remote_fullscreen_left(remote);

	/* Its events. */
	remote_unload(remote, gone);

	/* The message ports at home in it, then the page. */
	remote_forget_page(remote);
	cluster_drop_page(remote->home, remote->own);
	remote->own = NULL;
}

/*
 * The page shown fires beforeunload with its frames, in the task begun:
 * PAGE_UNLOAD_MS for its listeners, after which they are stopped; a page
 * whose script was stopped hears nothing.
 */
static void
remote_before_unload_run(
	struct view_remote *remote,
	struct vm_agent *agent)
{
	int stopped;

	if (remote->own->window == NULL)
		return;
	stopped = bind_window_was_terminated(remote->own->window);
	if (stopped)
		return;

	/* The deadline is set after the task began, which clears it. */
	vm_agent_set_deadline(agent, PAGE_UNLOAD_MS);
	(void)page_before_unload(remote->own);
	vm_agent_clear_deadline(agent);
}

/* Tells the view's agent that a frame answered the beforeunload of that serial. */
static void
remote_unload_answer(
	struct view_remote *remote,
	uint64_t serial)
{
	wb_mutex_lock(&remote->lock);
	if (remote->unload_answered < serial)
		remote->unload_answered = serial;
	wb_cond_broadcast(&remote->answered);
	wb_mutex_unlock(&remote->lock);
}

/* A pointer's, a finger's or a key's input, or the program's scroll gesture, for a frame's page (its task begun). */
static void
remote_input(
	struct view_remote *remote,
	struct remote_entry *entry)
{
	struct page_pointer pointer;
	struct page *page;
	unsigned actions;
	int canceled;
	int clicked;
	int order;
	int slid;
	int taken;
	int gripped;

	/* The page as it is now before its input, and the pointer's place in its document. */
	page = remote->own;
	pointer = entry->pointer;
	remote_pointer_place(page, &pointer);

	/* A key goes to an open picker, else to the focused element. */
	if (entry->kind == REMOTE_ENTRY_KEY) {
		taken = 0;
		(void)page_suggest_sync(page);
		if (page_picker_shown(page))
			(void)page_picker_key(page, entry->key, entry->text, entry->modifiers, strcmp(entry->type, "keydown") == 0, &taken);
		if (!taken)
			remote_key(remote, entry);
		return;
	}

	/* The program's scroll gesture. */
	if (entry->kind == REMOTE_ENTRY_SCROLL) {
		remote_gesture(remote, entry, &pointer);
		return;
	}

	/* A finger: its pointer events (the browser's answers are the parent's), or the mouse events of its tap. */
	if (entry->kind == REMOTE_ENTRY_TOUCH) {
		remote->over_inside = 0;
		if (entry->touch <= PAGE_TOUCH_CANCEL) {
			/* A finger an open picker takes is not the page's. */
			(void)page_picker_touch(page, entry->touch, entry->contact, &pointer, &taken);
			if (taken)
				return;
			(void)page_pointer_touch(page, entry->touch, entry->contact, &pointer, &actions);
			return;
		}

		/* The tap of a finger that had a slider was the slider's alone. */
		slid = page_pointer_slid(page, entry->contact);
		if (slid && pointer.button == BROWSER_BUTTON_PRIMARY)
			return;
		canceled = 0;
		pointer.contact = entry->contact;

		/* A tap on an open picker is the picker's (its press still says where the keys go). */
		(void)page_picker_button(page, &pointer, entry->touch == VIEW_REMOTE_TAP_PRESS, &taken);
		if (taken) {
			if (entry->touch == VIEW_REMOTE_TAP_PRESS)
				remote_focus_take(remote, REMOTE_FOCUS_PRESSED, entry->serial);
			return;
		}
		if (entry->touch == VIEW_REMOTE_TAP_PRESS) {
			if (pointer.button == BROWSER_BUTTON_PRIMARY)
				page_selecting_forget(page);
			(void)page_pointer_compat(page, PAGE_POINTER_PRESS, entry->contact, &pointer, &canceled);
			if (!canceled && pointer.button == BROWSER_BUTTON_PRIMARY) {
				/* The boxes as the listeners of the press left them, then those of the slider's input and of the focus. */
				(void)page_layout_current(page);
				(void)page_range_press(page, &pointer);
				remote_focus_take(remote, REMOTE_FOCUS_PRESSED, entry->serial);
				(void)page_layout_current(page);
				(void)page_focus_at(page, &pointer);
				(void)page_list_box_press(page, &pointer);
				page_list_bar_press(page, &pointer);
				(void)page_picker_press_default(page, &pointer);
			} else if (!canceled && pointer.button == BROWSER_BUTTON_SECONDARY) {
				/* A menu's press places the focus and the selection, with no slider or list box. */
				(void)page_layout_current(page);
				remote_focus_take(remote, REMOTE_FOCUS_PRESSED, entry->serial);
				(void)page_layout_current(page);
				(void)page_menu_press(page, &pointer);
			} else {
				remote_focus_decline(remote, entry->serial);
			}
			remote_menu(remote, &pointer);
			return;
		}
		(void)page_pointer_compat(page, PAGE_POINTER_RELEASE, entry->contact, &pointer, &canceled);
		if (pointer.button == BROWSER_BUTTON_PRIMARY) {
			(void)page_list_box_release(page, canceled);
			page_list_bar_release(page);
			page_grip_release(page);
			(void)page_range_release(page);
		}
		remote_click(remote, &pointer);
		if (pointer.button == BROWSER_BUTTON_PRIMARY) {
			remote_pointer_place(page, &pointer);
			(void)page_selecting_release(page, &pointer);
		}
		return;
	}

	/* A press elsewhere closes an open picker. */
	order = strcmp(entry->type, "pickerclose");
	if (order == 0) {
		(void)page_picker_close(page, 1);
		return;
	}

	/* Where the mouse is, unless it leaves the frame. */
	order = strcmp(entry->type, "leave");
	remote->over_inside = order != 0;
	remote->over_pointer = entry->pointer;

	/* A wheel goes to an open picker, else to the element under it, and scrolls; one the program has scrolled the view's page for is only told. */
	order = strcmp(entry->type, "wheel");
	if (order == 0) {
		(void)page_picker_wheel(page, &pointer, &taken);
		if (!taken)
			remote_wheel(remote, &pointer, entry->still);
		return;
	}
	order = strcmp(entry->type, "wheeltold");
	if (order == 0) {
		(void)page_wheel_event(page, &pointer, 0, &canceled);
		return;
	}

	/* The mouse leaves the frame: out and leave for the element it was over. */
	order = strcmp(entry->type, "leave");
	if (order == 0) {
		remote->press_button = -1;
		(void)page_pointer_mouse(page, PAGE_POINTER_LEAVE, &pointer, &canceled);
		page_list_bar_release(page);
		page_grip_release(page);
		(void)page_range_release(page);
		page_selecting_forget(page);
		return;
	}

	/* A press given up: no mouseup and no click, its capture and drags end, and Space is not armed. */
	order = strcmp(entry->type, "cancel");
	if (order == 0) {
		remote->press_button = -1;
		page->space_armed = 0;
		(void)page_pointer_mouse(page, PAGE_POINTER_CANCEL, &pointer, &canceled);
		(void)page_list_box_release(page, 1);
		page_list_bar_release(page);
		page_grip_release(page);
		(void)page_range_release(page);
		page_selecting_forget(page);
		return;
	}

	/* A move: the boundary events, pointermove and mousemove (to the element that captures the pointer, if one does). */
	order = strcmp(entry->type, "mousemove");
	if (order == 0) {
		/* Over an open picker it only moves the highlight. */
		(void)page_picker_move(page, &pointer, &taken);
		if (taken)
			return;
		(void)page_pointer_mouse(page, PAGE_POINTER_MOVE, &pointer, &canceled);
		if (!canceled) {
			(void)page_list_box_drag(page, &pointer);
			page_list_bar_drag(page, &pointer);
			(void)page_range_drag(page, &pointer);
		}

		/* A held resize grip takes the move: no selection goes on. */
		gripped = 0;
		(void)page_grip_drag(page, &pointer, &gripped);
		if (!gripped)
			(void)page_selecting_drag(page, &pointer);
		return;
	}

	/* A press: pointerdown and mousedown; it remembers its button and place, and the main button's moves the focus unless it was canceled. */
	order = strcmp(entry->type, "mousedown");
	if (order == 0) {
		/* A press an open picker takes is not the page's. */
		(void)page_picker_button(page, &pointer, 1, &taken);
		if (taken) {
			remote->press_button = -1;
			remote_focus_take(remote, REMOTE_FOCUS_PRESSED, entry->serial);
			return;
		}
		(void)page_pointer_mouse(page, PAGE_POINTER_PRESS, &pointer, &canceled);
		remote->press_button = pointer.button;
		remote->press_x = pointer.client_x;
		remote->press_y = pointer.client_y;
		if (pointer.button == BROWSER_BUTTON_PRIMARY)
			page_selecting_forget(page);
		/* A press on a resize grip is the grip's: it moves no focus. */
		gripped = 0;
		if (!canceled && pointer.button == BROWSER_BUTTON_PRIMARY)
			(void)page_grip_press(page, &pointer, &gripped);
		if (gripped) {
			remote_focus_decline(remote, entry->serial);
		} else if (!canceled && pointer.button == BROWSER_BUTTON_PRIMARY) {
			/* The boxes as the listeners of the press left them, then those of the slider's input and of the focus. */
			(void)page_layout_current(page);
			(void)page_range_press(page, &pointer);
			remote_focus_take(remote, REMOTE_FOCUS_PRESSED, entry->serial);
			(void)page_layout_current(page);
			(void)page_focus_pressed(page, &pointer);
			(void)page_list_box_press(page, &pointer);
			page_list_bar_press(page, &pointer);
			(void)page_picker_press_default(page, &pointer);
		} else if (!canceled &&
		    (pointer.button == BROWSER_BUTTON_SECONDARY || pointer.button == BROWSER_BUTTON_MIDDLE)) {
			/* A menu's press, and the middle button's, place the focus and the selection, with no slider or list box. */
			(void)page_layout_current(page);
			remote_focus_take(remote, REMOTE_FOCUS_PRESSED, entry->serial);
			(void)page_layout_current(page);
			(void)page_menu_press(page, &pointer);
		} else {
			remote_focus_decline(remote, entry->serial);
		}
		remote_menu(remote, &pointer);
		return;
	}
	order = strcmp(entry->type, "mouseup");
	if (order != 0)
		return;

	/* The release of a press an open picker took, or one on a row of it, is the picker's. */
	(void)page_picker_button(page, &pointer, 0, &taken);
	if (taken) {
		remote->press_button = -1;
		return;
	}

	/* A release is a click of its own button when a press of any button went down nearly there with no release since; any release ends the press. */
	clicked = 0;
	if (remote->press_button != -1 &&
	    abs(pointer.client_x - remote->press_x) <= REMOTE_CLICK_SLOP && abs(pointer.client_y - remote->press_y) <= REMOTE_CLICK_SLOP)
		clicked = 1;
	remote->press_button = -1;

	/* The release (pointerup and mouseup), then the click, even when mouseup was canceled. */
	(void)page_pointer_mouse(page, PAGE_POINTER_RELEASE, &pointer, &canceled);
	if (pointer.button == BROWSER_BUTTON_PRIMARY) {
		(void)page_list_box_release(page, canceled);
		page_list_bar_release(page);
		page_grip_release(page);
		(void)page_range_release(page);
	}

	/* The main button's click comes wherever the button went up, unless the press could have begun a drag and drop. */
	if (clicked || page->pointers[0].click_far)
		remote_click(remote, &pointer);
	if (pointer.button == BROWSER_BUTTON_PRIMARY) {
		remote_pointer_place(page, &pointer);
		(void)page_selecting_release(page, &pointer);
	}
}

/*
 * Lays a frame's page out as it is now and places the pointer in its document by the scroll it has then, as the view
 * does for its own page (view_update, view_pointer_at): a script may have changed the boxes or scrolled since.
 */
static void
remote_pointer_place(
	struct page *page,
	struct page_pointer *pointer)
{
	(void)page_layout_current(page);
	pointer->x = pointer->client_x + (int)page->scroll_x;
	pointer->y = pointer->client_y + (int)page->scroll_y;
}

/*
 * A key's input for a frame's page, in the order the view does it for its
 * own page (browser_view_key): keydown or keyup at the focused element, the
 * release of an armed Space, keypress for a key that types text or for Enter,
 * the focused control's editing, then the key's default action.  An error
 * ends the key.
 */
static void
remote_key(
	struct view_remote *remote,
	const struct remote_entry *entry)
{
	struct bind_key event;
	struct bind_key typed;
	struct page *page;
	unsigned held;
	uint32_t browser_modifiers;
	int command;
	int known;
	int pressed;
	double delta_x;
	double delta_y;
	int space;
	int enter;
	int canceled;
	int handled;
	int armed;
	int step;
	int kept;

	/* The key as the page sees it. */
	page = remote->own;
	memset(&event, 0, sizeof(event));
	event.key = entry->key;
	event.code = entry->code;
	event.repeat = entry->repeat;
	event.modifiers = entry->modifiers;
	pressed = strcmp(entry->type, "keydown") == 0;
	space = strcmp(entry->key, " ") == 0;
	enter = strcmp(entry->key, "Enter") == 0;
	held = entry->modifiers & (BIND_MOD_CTRL | BIND_MOD_ALT | BIND_MOD_META);

	/* keydown or keyup. */
	canceled = 0;
	if (page_key_event(page, entry->type, &event, &canceled) != 0)
		return;

	/* A release of Space presses what its press armed, unless keyup was canceled or the focus left it. */
	if (!pressed) {
		armed = 0;
		if (space)
			armed = page_space_release(page);
		if (armed && !canceled && (held & ~BIND_MOD_CTRL) == 0U)
			remote_activate(remote, 1);
		return;
	}

	/* A canceled keydown has no default action. */
	if (canceled)
		return;

	/* Space arms the focused element it presses. */
	if (space && (held & ~BIND_MOD_CTRL) == 0U)
		(void)page_space_press(page);

	/* keypress, with the text as its key (Enter under its own name). */
	if ((entry->text != NULL || enter) && held == 0U) {
		typed = event;
		if (entry->text != NULL && !enter)
			typed.key = entry->text;
		if (page_key_event(page, "keypress", &typed, &canceled) != 0 || canceled)
			return;
	}

	/* The clipboard's keys: copy, cut, paste and select all. */
	browser_modifiers = 0U;
	if ((entry->modifiers & BIND_MOD_SHIFT) != 0U)
		browser_modifiers |= BROWSER_MOD_SHIFT;
	if ((entry->modifiers & BIND_MOD_CTRL) != 0U)
		browser_modifiers |= BROWSER_MOD_CTRL;
	if ((entry->modifiers & BIND_MOD_ALT) != 0U)
		browser_modifiers |= BROWSER_MOD_ALT;
	if ((entry->modifiers & BIND_MOD_META) != 0U)
		browser_modifiers |= BROWSER_MOD_META;
	known = view_clipboard_command_of(entry->key, entry->code, browser_modifiers, &command);
	if (known) {
		remote_clipboard_key(remote, entry, command, browser_modifiers);
		return;
	}

	/* The focused text control, then a closed select, a slider or a radio button, takes the text and the keys that are its own. */
	handled = 0;
	if (page_edit_key(page, entry->key, entry->code, entry->text, entry->modifiers, &handled) != 0 || handled)
		return;
	if (page_select_key(page, entry->key, entry->text, entry->modifiers, &handled) != 0 || handled)
		return;
	if (page_range_key(page, entry->key, entry->modifiers, &handled) != 0 || handled)
		return;
	if (page_radio_key(page, entry->key, entry->modifiers, &handled) != 0 || handled)
		return;
	if (page_media_key(page, entry->key, entry->modifiers, &handled) != 0 || handled)
		return;
	if (page_close_key(page, entry->key, entry->modifiers, &handled) != 0 || handled)
		return;

	/* A PDF's viewer at the focus takes its own zoom keys before the view's page is made larger or smaller. */
	if (entry->history == VIEW_ZOOM_IN || entry->history == VIEW_ZOOM_OUT || entry->history == VIEW_ZOOM_NONE) {
		handled = page_pdf_key(page, entry->key, entry->modifiers);
		if (handled)
			return;
	}

	/* The view's own action of the key, which the view does. */
	if (entry->history != VIEW_HISTORY_NONE) {
		(void)remote_say(remote, REMOTE_UP_HISTORY, entry->history, 0, entry->navigation);
		return;
	}

	/* A PDF's viewer at the focus takes its zoom keys and the arrows across. */
	if (page_pdf_key(page, entry->key, entry->modifiers))
		return;

	/* The focus and the activation, with neither Alt nor Meta (Ctrl+Tab belongs to the program around the view). */
	if ((held & ~BIND_MOD_CTRL) != 0U)
		return;
	if (enter) {
		remote_activate(remote, 0);
		return;
	}
	if (strcmp(entry->key, "Tab") == 0) {
		if (held == 0U)
			remote_focus_move(remote, (entry->modifiers & BIND_MOD_SHIFT) != 0U);
		return;
	}

	/* The scroll: the innermost scroller around what has the keys, the frame's document, or what is around the frame. */
	step = page_scroll_key_step(page, entry->key, (entry->modifiers & BIND_MOD_SHIFT) != 0U);
	if (step == PAGE_SCROLL_NONE)
		return;
	(void)page_layout_current(page);
	if (page_scroll_step(page, NULL, step))
		return;
	page_scroll_step_distance(step, (double)page->viewport_height, &delta_x, &delta_y);
	if (!entry->still && page_scroll_own(page, 1, delta_x, delta_y))
		return;

	/* What is around the frame may move, unless the document keeps the scroll to itself. */
	kept = page_scroll_root_kept(page, delta_x, delta_y);
	if (!kept)
		remote_scroll_unused(remote, step, 0.0, 0.0);
}

/*
 * A wheel over a frame's page (its task begun): the wheel event, and unless a
 * listener canceled it the innermost scroller under it that can move takes the
 * distance, then the frame's document (not when the iframe keeps it still);
 * when neither can, what is around the frame may, unless a scroller or the
 * document keeps the scroll to itself (overscroll-behavior).
 */
static void
remote_wheel(
	struct view_remote *remote,
	const struct page_pointer *pointer,
	int still)
{
	struct page *page;
	int canceled;
	int scrolled;
	int zoomed;
	int kept;
	int error;

	/* The event, on the page as it is laid out now, and the scrollers inside (Control with the wheel scrolls here: the view's zoom is its own). */
	page = remote->own;
	(void)page_layout_current(page);
	error = page_wheel_turn(page, pointer, 0, &canceled, &scrolled, &zoomed);
	if (error != 0 || canceled || scrolled)
		return;

	/* The frame's document, which the turns after one that moved it are for, also at its end. */
	scrolled = !still && page_scroll_own(page, 1, pointer->delta_x, pointer->delta_y);
	if (scrolled)
		page->wheel_latch = &page->document->node;
	if (page->wheel_latch == &page->document->node)
		return;

	/* Then what is around the frame, unless the document keeps the scroll to itself. */
	kept = page_scroll_root_kept(page, pointer->delta_x, pointer->delta_y);
	if (!kept)
		remote_scroll_unused(remote, PAGE_SCROLL_NONE, pointer->delta_x, pointer->delta_y);
}

/* Tells the view's agent that nothing in a frame could scroll by a key's step, or a wheel's distance: only that, and what the view itself gave the frame. */
static void
remote_scroll_unused(
	struct view_remote *remote,
	int step,
	double delta_x,
	double delta_y)
{
	struct remote_up up;

	/* The entry (without memory for it, the wheel or the key scrolls nothing). */
	memset(&up, 0, sizeof(up));
	up.kind = REMOTE_UP_SCROLL;
	up.target = BIND_REMOTE_TOP;
	up.op = step;
	up.cluster = remote->home->number;
	up.delta_x = delta_x;
	up.delta_y = delta_y;
	bind_tape_init(&up.tape);
	(void)remote_up(remote, &up);
}

/*
 * A step of the program's scroll gesture in a frame's page (its task begun): its
 * beginning finds the scroller it moves and keeps it, a move moves that one and
 * nothing else, inside its range, and its end lets it go.  The program can read on
 * which axis a move moved nothing, so that a glide past the scroller's end is over.  A
 * scroller kept is gone with the page, and nothing moves for the gesture any more.
 */
static void
remote_gesture(
	struct view_remote *remote,
	const struct remote_entry *entry,
	const struct page_pointer *pointer)
{
	struct page_pointer turn;
	struct page *page;
	struct dom_node *scroller;
	int moved_x;
	int moved_y;
	int left;
	int canceled;

	/* The beginning. */
	page = remote->own;
	if (entry->touch == REMOTE_SCROLL_BEGIN) {
		remote_gesture_begin(remote, entry, pointer);
		return;
	}

	/* A gesture an open list holds moves the list, which does not move across. */
	if (page->picker_gesture == entry->contact) {
		if (entry->touch == REMOTE_SCROLL_END) {
			page->scroll_gesture = 0U;
			page->picker_gesture = 0U;
			return;
		}
		(void)page_layout_current(page);
		moved_y = page_picker_scroll_by(page, pointer->delta_y);
		if (pointer->delta_x != 0.0 || !moved_y)
			remote_gesture_stopped(remote, entry->contact, pointer->delta_x, moved_y ? 0.0 : pointer->delta_y);
		return;
	}

	/* The page hears of a touch pad's move, or gets it as a turn of the wheel. */
	if (page->pad_gesture == entry->contact && entry->touch == REMOTE_SCROLL_BY) {
		left = page_pad_move(page, pointer->delta_x, pointer->delta_y, &turn);
		if (page->pad_turns) {
			if (left)
				remote_wheel(remote, &turn, page->pad_still);
			return;
		}

		/* One of a scroller's only tells it. */
		if (left)
			(void)page_wheel_event(page, &turn, 0, &canceled);
	}

	/* The rest is of the gesture that has a scroller here; without one, a move is at its end. */
	if (page->scroll_gesture != entry->contact || page->scroll_latch == NULL) {
		if (entry->touch == REMOTE_SCROLL_BY)
			remote_gesture_stopped(remote, entry->contact, pointer->delta_x, pointer->delta_y);
		return;
	}
	if (entry->touch == REMOTE_SCROLL_END) {
		scroller = page->scroll_latch;
		page->scroll_latch = NULL;
		page->scroll_gesture = 0U;

		/* A scroller that snaps comes to rest now that the gesture is over. */
		(void)page_snap_rest(page, scroller);
		return;
	}

	/* Each axis by itself: one it does not move on is at its end, also while it moves on the other. */
	(void)page_layout_current(page);
	moved_x = remote_gesture_move(page, pointer->delta_x, 0.0);
	moved_y = remote_gesture_move(page, 0.0, pointer->delta_y);
	if (!moved_x || !moved_y)
		remote_gesture_stopped(remote, entry->contact, moved_x ? 0.0 : pointer->delta_x, moved_y ? 0.0 : pointer->delta_y);
}

/* Moves the scroller the gesture keeps, the frame's document or a scroller inside: whether it moved. */
static int
remote_gesture_move(
	struct page *page,
	double delta_x,
	double delta_y)
{
	if (page->scroll_latch == &page->document->node)
		return page_scroll_own(page, 1, delta_x, delta_y);
	return page_scroll_move(page, page->scroll_latch, delta_x, delta_y, NULL);
}

/*
 * The program's scroll gesture begins over a frame's page: an open list under the
 * place that scrolls is the gesture's; else the innermost scroller under the place
 * that can move toward its distance, or the frame's document (not when the iframe
 * keeps it still).  One that keeps the scroll to itself (overscroll-behavior) is
 * the gesture's too: it stays at its end, a move back moves it, and nothing around
 * it moves.  The view's agent is told only whether there is one.
 */
static void
remote_gesture_begin(
	struct view_remote *remote,
	const struct remote_entry *entry,
	const struct page_pointer *pointer)
{
	struct page_scroll_state state;
	struct remote_up up;
	struct page *page;
	struct dom_node *target;
	struct dom_node *scroller;
	int offset_x;
	int offset_y;
	int blank;
	int moves;
	int picks;
	int stopped;
	int there;
	int error;

	/* The scroller around the element under the place, on the page as it is laid out now (an image map's area is looked for by its point: its map may be outside the img's ancestors). */
	page = remote->own;
	scroller = NULL;
	memset(&state, 0, sizeof(state));
	(void)page_layout_current(page);
	page->picker_gesture = 0U;

	/* The page hears of a touch pad's first move, and may stop it: its moves are turns of the wheel then. */
	stopped = 0;
	if (pointer->pad) {
		(void)page_pad_begin(page, entry->contact, pointer, 1);
		page->pad_still = entry->still;
		stopped = page->pad_turns;
		(void)page_layout_current(page);
	}

	/* The scroller, or an open list. */
	picks = 0;
	if (!stopped)
		picks = page_picker_scroll_range(page, pointer, &state);
	error = 0;
	if (!picks && !stopped)
		error = page_input_target_at(page, pointer->x, pointer->y, 0, &target, &blank);
	if (!picks && !stopped && error == 0) {
		if (target != NULL && dom_element_is(target, DOM_NS_HTML, DOM_TAG_AREA))
			target = page_hit_node(page, pointer->x, pointer->y, &offset_x, &offset_y);
		if (target != NULL)
			scroller = page_scroll_find(page, target, pointer->delta_x, pointer->delta_y, &state);
		if (state.kept)
			scroller = state.keeper;
		if (scroller == NULL && !entry->still) {
			moves = page_scroll_own(page, 0, pointer->delta_x, pointer->delta_y);
			if (moves)
				scroller = &page->document->node;
		}
	}

	/* A root element that keeps the scroll makes the gesture the frame's, with its document unless the iframe keeps it still. */
	there = scroller != NULL || picks || stopped;
	if (!there) {
		there = page_scroll_root_kept(page, pointer->delta_x, pointer->delta_y);
		if (there && !entry->still)
			scroller = &page->document->node;
	}
	page->scroll_latch = scroller;
	page->scroll_gesture = there ? entry->contact : 0U;
	page->picker_gesture = picks ? entry->contact : 0U;

	/* The answer (without memory for it, the view stops waiting by itself). */
	memset(&up, 0, sizeof(up));
	up.kind = REMOTE_UP_GESTURE;
	up.target = BIND_REMOTE_TOP;
	up.op = there;
	up.a = entry->contact;
	up.cluster = remote->home->number;
	bind_tape_init(&up.tape);
	(void)remote_up(remote, &up);
}

/* Ends the range the program is given for the frame's scroller where the gesture put it, on the sides a move (its distance) could not move it to. */
static void
remote_gesture_stopped(
	struct view_remote *remote,
	uint32_t gesture,
	double delta_x,
	double delta_y)
{
	struct view_remotes *remotes;

	/* Only the gesture held, under the frames' lock. */
	remotes = remote->remotes;
	wb_mutex_lock(&remotes->lock);

	if (remotes->gesture_frame == remote->number && remotes->gesture == gesture)
		remote_target_end(&remotes->gesture_target, delta_x, delta_y);

	wb_mutex_unlock(&remotes->lock);
}

/* Ends a scroller's range at its place on the sides a move (its distance) goes to. */
static void
remote_target_end(
	struct browser_scroll_target *target,
	double delta_x,
	double delta_y)
{
	if (delta_x > 0.0)
		target->high_x = target->x;
	if (delta_x < 0.0)
		target->low_x = target->x;
	if (delta_y > 0.0)
		target->high_y = target->y;
	if (delta_y < 0.0)
		target->low_y = target->y;
}

/* Activates the focused element of a frame's page (Enter, or Space let go): its click, and its link is followed unless the click was canceled. */
static void
remote_activate(
	struct view_remote *remote,
	int space)
{
	struct wb_buffer href;
	int found;
	int error;

	/* The click, and the link, which is the frame's navigation. */
	wb_buffer_init(&href);
	found = 0;
	error = page_activate_focused(remote->own, space, &href, &found);
	if (error == 0 && found && href.length != 0)
		(void)remote_navigate_own(remote, wb_buffer_string(&href));
	wb_buffer_release(&href);
}

/*
 * A frame's page hears whether the frame has the focus.  Tab that goes into
 * the frame moves it to the page's first stop, or its last going back; a page
 * with nothing to stop at hears nothing, and the focus goes on in the parent's
 * document.
 */
static void
remote_focus_set(
	struct view_remote *remote,
	const struct remote_entry *entry)
{
	int left;

	/* Nothing in the page for Tab, asked of the page as it is laid out now. */
	if (entry->enter != 0) {
		(void)page_layout_current(remote->own);
		if (!page_focus_any(remote->own)) {
			(void)remote_say(remote, REMOTE_UP_LEAVE, entry->enter < 0, 0, 0);
			return;
		}
	}

	/* The page's focus, with what the keys type, then the stop. */
	page_text_mode(remote->own, remote->text_mode);
	(void)page_frame_focus(remote->own, entry->held, entry->focused);
	if (entry->enter != 0)
		(void)page_focus_move(remote->own, entry->enter < 0, &left);
}

/* Moves the focus in a frame's page (Tab); past an end it goes on in the parent's document. */
static void
remote_focus_move(
	struct view_remote *remote,
	int backward)
{
	int left;
	int error;

	/* The order of the elements is the page's as it is laid out now. */
	(void)page_layout_current(remote->own);
	error = page_focus_move(remote->own, backward, &left);
	if (error == 0 && left)
		(void)remote_say(remote, REMOTE_UP_LEAVE, backward, 0, 0);
}

/*
 * A press in a frame, or its page's script, takes the focus of the view's page
 * (on its thread, in a task of its page): its page has it from now, and the
 * view's agent hears of it.  Nothing changes when the frame has it, but a press
 * the view waits for (serial, 0: none) is answered.
 */
static void
remote_focus_take(
	struct view_remote *remote,
	int op,
	uint64_t serial)
{
	int error;

	/* The frame has it already. */
	if (remote->held) {
		if (serial != 0)
			(void)remote_say(remote, REMOTE_UP_FOCUS, op, serial, 0);
		return;
	}

	/* The view's agent moves the page's focus to the iframe; without memory to ask it, the frame takes none. */
	error = remote_say(remote, REMOTE_UP_FOCUS, op, serial, 0);
	if (error != 0)
		return;

	/* The frame has the focus as far as the view has its program's. */
	wb_mutex_lock(&remote->remotes->lock);

	remote->focused = remote->remotes->focused;

	wb_mutex_unlock(&remote->remotes->lock);
	remote->held = 1;

	/* The page hears that it has it. */
	(void)page_frame_focus(remote->own, 1, remote->focused);
}

/* The page of a frame moves its focus to something in it (page.h's focus_claim). */
static void
remote_focus_claim(
	void *context)
{
	remote_focus_take(context, REMOTE_FOCUS_SCRIPT, 0);
}

/* A press in a frame did not take the focus (on its thread): the keys go where the focus is. */
static void
remote_focus_decline(
	struct view_remote *remote,
	uint64_t serial)
{
	(void)remote_say(remote, REMOTE_UP_FOCUS, REMOTE_FOCUS_DECLINED, serial, 0);
}

/* An input method's text for the focused field of a frame's page (its task begun); one for another field is dropped. */
static void
remote_text(
	struct view_remote *remote,
	const struct remote_entry *entry)
{
	struct page *page;
	uint64_t session;

	/* A frame without the focus composes nothing. */
	page = remote->own;
	if (!remote->held)
		return;

	/* The end of the composing is not held to a session: the keys went elsewhere, and what was composed stays. */
	if (entry->op == VIEW_TEXT_FINISH) {
		(void)page_compose_commit(page, page_focused_element(page));
		return;
	}

	/* The text was made for another field or document than the focus is on now. */
	session = (uint64_t)remote->documents << 32;
	session |= page_compose_session(page);
	if (entry->session != session)
		return;

	/* The composing, or the commit. */
	if (entry->op == VIEW_TEXT_COMPOSE) {
		(void)page_compose(page, entry->text, entry->begin, entry->cursor);
		return;
	}
	(void)page_commit_text(page, entry->text, entry->before, entry->after);
}

/*
 * Tells the view, when it changed, what its text input is to know of a
 * frame's focused field (on the frame's thread, after its commit): nothing
 * of a frame without a document or the focus, so that no field's value
 * stays.  Reports 0, or ENOMEM to try again.
 */
static int
remote_text_tell(
	struct view_remote *remote)
{
	struct view_remotes *remotes;
	struct view_text_state state;
	struct view_text_state old;
	struct page *page;
	char *text;
	int same;

	/* The state of the field the frame's focus is on. */
	remotes = remote->remotes;
	memset(&state, 0, sizeof(state));
	state.purpose = BROWSER_TEXT_PURPOSE_NORMAL;
	state.done = remote->text_done;
	page = remote->own;
	if (page != NULL && remote->held) {
		/* The session first: finding the focused document may end a composition. */
		state.session = (uint64_t)remote->documents << 32;
		state.session |= page_compose_session(page);
		view_text_target_of(page, layout_place_from_px((float)page->scroll_x), layout_place_from_px((float)page->scroll_y), &state);

		/* The value around the caret. */
		text = malloc(VIEW_SNAPSHOT_TEXT_MAX);
		if (text == NULL)
			return ENOMEM;
		state.has_context = view_text_context_of(page, text, VIEW_SNAPSHOT_TEXT_MAX, &state.cursor, &state.purpose, &state.hints);
		if (state.has_context)
			state.text = text;
		else
			free(text);
	}

	/* Put in place of the last one when it differs; a frame that ended or is to move writes nothing. */
	memset(&old, 0, sizeof(old));
	wb_mutex_lock(&remotes->lock);

	if (!remote->ending && remote->cluster == remote->home) {
		same = remote_text_same(&remote->text, &state);
		if (!same) {
			old = remote->text;
			remote->text = state;
			state.text = NULL;
			view_frames_ring(remotes->frames, NULL);
		}
	}

	wb_mutex_unlock(&remotes->lock);
	free(old.text);
	free(state.text);

	/* Succeeded: the view has the latest state. */
	return 0;
}

/* Tells whether two states of a field say the same. */
static int
remote_text_same(
	const struct view_text_state *one,
	const struct view_text_state *other)
{
	int order;

	/* What the field takes and where its caret is. */
	if (one->target != other->target || one->placed != other->placed)
		return 0;
	if (one->caret.x != other->caret.x || one->caret.y != other->caret.y)
		return 0;
	if (one->caret.width != other->caret.width || one->caret.height != other->caret.height)
		return 0;

	/* The session and the answered text. */
	if (one->session != other->session || one->done != other->done)
		return 0;

	/* The value around the caret. */
	if (one->has_context != other->has_context || one->cursor != other->cursor)
		return 0;
	if (one->purpose != other->purpose || one->hints != other->hints)
		return 0;
	if (one->text == NULL || other->text == NULL)
		return one->text == other->text;
	order = strcmp(one->text, other->text);
	return order == 0;
}

/* Copies a field's state with a text of its own; without memory for it, without the value around the caret. */
static void
remote_text_copy(
	struct view_text_state *copy,
	const struct view_text_state *state)
{
	*copy = *state;
	if (state->text == NULL)
		return;
	copy->text = remote_strdup(state->text, strlen(state->text));
	if (copy->text == NULL)
		copy->has_context = 0;
}

/* Reports the number of the frame that the page's focused iframe shows (0: none). */
static uint64_t
remote_focused_frame(
	struct page *page)
{
	struct dom_element *element;
	struct view_remote *remote;

	/* No page has no focus. */
	if (page == NULL)
		return 0;

	/* The focused element's frame, if it is an iframe of another agent's. */
	element = page_focused_element(page);
	if (element == NULL || element->frame_remote == NULL)
		return 0;
	remote = element->frame_remote;
	return remote->number;
}

/*
 * Queues an entry of a kind and an op for the view's page's own thread (on the
 * frame's thread), with the press it answers or the count of navigations of its
 * key (0: neither), said by the document of the cluster that has the frame.
 * Reports 0, ENOENT once the frame ended, or ENOMEM.
 */
static int
remote_say(
	struct view_remote *remote,
	int kind,
	int op,
	uint64_t serial,
	int64_t navigation)
{
	struct remote_up up;
	int error;

	/* The entry. */
	memset(&up, 0, sizeof(up));
	up.kind = kind;
	up.target = BIND_REMOTE_TOP;
	up.op = op;
	up.cluster = remote->home->number;
	up.serial = serial;
	up.navigation = navigation;
	bind_tape_init(&up.tape);

	/* To the view's agent. */
	error = remote_up(remote, &up);
	return error;
}

/*
 * The contextmenu that follows the press of the secondary button, even a
 * canceled one; one the page did not cancel lets the program show its menu.
 */
static void
remote_menu(
	struct view_remote *remote,
	struct page_pointer *pointer)
{
	unsigned edits;
	int canceled;
	int error;

	if (pointer->button == BROWSER_BUTTON_SECONDARY) {
		/* The page as the listeners of the press left it. */
		remote_pointer_place(remote->own, pointer);
		(void)page_mouse_event(remote->own, "contextmenu", pointer, &canceled);

		/* The view is told what can be done now, after the listeners; a lack of memory shows no menu. */
		if (!canceled) {
			error = page_menu_edits(remote->own, &edits);
			if (error == 0)
				(void)remote_say(remote, REMOTE_UP_MENU, (int)edits, 0, 0);
		}
	}
}

/*
 * The click where a button or a finger went up, in the order of the view's own page (view_click): the main button's
 * click goes to the element its press and release chose (a finger's, to the one under it), which a script may cancel,
 * and then does what that element does and follows its link; another button's click is auxclick, which follows nothing.
 */
static void
remote_click(
	struct view_remote *remote,
	struct page_pointer *pointer)
{
	struct wb_buffer href;
	struct page *page;
	int canceled;
	int follow;
	int error;

	/* The page as the listeners of the release left it. */
	page = remote->own;
	remote_pointer_place(page, pointer);
	if (pointer->button != BROWSER_BUTTON_PRIMARY) {
		error = page_mouse_event(page, "auxclick", pointer, &canceled);

		/* The middle button's click the frame did not cancel opens the link under it in a window behind the page. */
		if (error == 0 && !canceled && pointer->button == BROWSER_BUTTON_MIDDLE)
			(void)page_link_click_apart(page, pointer);
		return;
	}

	/* The click, which a script may cancel. */
	error = page_mouse_click(page, pointer, &canceled);
	if (error != 0 || canceled) {
		page->pointers[0].click = NULL;
		page->pointers[0].link = NULL;
		return;
	}

	/* What the element does, on the page as the click's listeners left it, and the link the frame follows itself. */
	(void)page_layout_current(page);
	wb_buffer_init(&href);
	follow = 0;
	error = page_click_activate(page, pointer, &href, &follow);
	if (error == 0 && follow)
		(void)remote_navigate_own(remote, wb_buffer_string(&href));
	wb_buffer_release(&href);
}

/* Tells the parent's agent once that the frame's document loaded (its window's load ran). */
static void
remote_loaded_check(
	struct view_remote *remote)
{
	struct remote_up up;
	int waiting;

	/* The frames' count its proxies tell. */
	remote_note_frames(remote);

	/* Once, after the load ran. */
	if (remote->told || remote->own->load_pending)
		return;
	waiting = page_load_waiting(remote->own);
	if (waiting)
		return;
	remote->told = 1;
	memset(&up, 0, sizeof(up));
	up.kind = REMOTE_UP_LOADED;
	up.target = BIND_REMOTE_PARENT;
	bind_tape_init(&up.tape);
	(void)remote_up(remote, &up);
}

/*
 * Goes to a fragment of the frame's document, as its parent asked (in a task of
 * the frame's agent).  A document that has another URL by now is not moved:
 * the parent is told to load the source.  The parent hears nothing of a move a
 * listener canceled, nor of one before the document's load was told, which
 * fires the iframe's load itself.
 */
static void
remote_fragment_run(
	struct view_remote *remote,
	const struct remote_entry *entry)
{
	struct bind_window *window;
	struct wb_buffer now;
	struct remote_up up;
	const char *text;
	size_t length;
	size_t wanted;
	int whole;
	int moved;
	int how;
	int error;

	/* The document's URL now, which its own scripts may have changed since the parent compared it. */
	window = remote->own->window;
	wb_buffer_init(&now);
	error = ENOENT;
	if (window->host.location != NULL)
		error = window->host.location(window->host.context, BIND_LOCATION_HREF, &now);

	/* Only the fragment may differ: what is before "#" is the same text. */
	whole = 1;
	if (error == 0) {
		text = wb_buffer_string(&now);
		length = strcspn(text, "#");
		wanted = strcspn(entry->url, "#");
		if (length == wanted && memcmp(text, entry->url, length) == 0)
			whole = 0;
	}
	wb_buffer_release(&now);

	/* Moves the document, and tells the parent only of a move that the frame's load was already told before. */
	if (!whole) {
		how = BIND_FRAGMENT_FOREIGN;
		if (entry->op != 0)
			how = BIND_FRAGMENT_REPLACE;
		moved = 0;
		(void)bind_frame_fragment(window, entry->url, how, &moved);
		if (!moved || !remote->told)
			return;
	}

	/* The answer, which the parent takes for the request of this generation. */
	memset(&up, 0, sizeof(up));
	up.kind = REMOTE_UP_FRAGMENT;
	up.target = BIND_REMOTE_PARENT;
	up.op = whole;
	up.serial = entry->serial;
	up.a = entry->handle;
	bind_tape_init(&up.tape);
	(void)remote_up(remote, &up);
}

/* A navigation the frame's script asked for (its location): its parent loads it into the iframe. */
static void
remote_script_navigation(
	struct view_remote *remote)
{
	struct bind_origin initiator;
	struct wb_buffer referrer;
	struct bind_post *post;
	char *location;
	char *rules;
	int foreign;
	int given;
	int replace;
	int policy;

	/* A window.stop() there has no load of this program's to give up. */
	(void)bind_take_stop(remote->own->window);

	/* The request, and the window whose script asked when it was another's (its referrer is taken before the request is). */
	foreign = bind_navigation_initiator(remote->own->window, &initiator);
	wb_buffer_init(&referrer);
	given = bind_navigation_referrer(remote->own->window, &referrer);
	location = bind_take_navigation(remote->own->window, &replace, &policy, &post, &rules);

	/* Nothing asked. */
	if (location == NULL) {
		free(rules);
		free(post);
		free(location);
		wb_buffer_release(&referrer);
		return;
	}

	/* The document of the window that asked is the referrer, else this frame's own. */
	if (!given)
		(void)bind_window_referrer_url(remote->own->window, &referrer);
	if (policy == 0)
		policy = bind_window_referrer_policy(remote->own->window);
	(void)remote_navigate_self(remote, location, replace, foreign ? &initiator : NULL, referrer.length != 0 ? wb_buffer_string(&referrer) : NULL, policy, rules, post);
	wb_buffer_release(&referrer);
	free(rules);
	free(post);
	free(location);
}

/* Asks the frame's parent to load a URL into the iframe as the frame's own document's navigation, which that document is the referrer of. */
static int
remote_navigate_own(
	struct view_remote *remote,
	const char *url)
{
	struct wb_buffer referrer;
	struct wb_buffer resolved;
	char *rules;
	int error;

	/* The frame's own document is the referrer. */
	wb_buffer_init(&referrer);
	wb_buffer_init(&resolved);
	rules = NULL;
	error = bind_window_referrer_url(remote->own->window, &referrer);

	/* The target as the request to the parent reads it, so that its scheme is told however the link spelled it. */
	if (error == 0)
		error = page_resolve_document(remote->own->base, url, &resolved);
	if (error == 0)
		error = bind_navigation_rules(remote->own->window, wb_buffer_string(&resolved), &rules);
	if (error == 0)
		error = remote_navigate_self(remote, url, 0, NULL, referrer.length != 0 ? wb_buffer_string(&referrer) : NULL, bind_window_referrer_policy(remote->own->window), rules, NULL);

	/* The copies go on either outcome. */
	wb_buffer_release(&referrer);
	wb_buffer_release(&resolved);
	free(rules);

	/* Reports why the parent was not asked, if it was not. */
	if (error != 0)
		return error;

	/* Succeeded: the request is queued for the parent. */
	return 0;
}

/*
 * Asks the frame's parent to load a URL (resolved against the frame's page) into the iframe, as initiator's navigation
 * (NULL: the frame's page's own), with the URL of the document that started it as its referrer (NULL: none) under
 * referrer_policy (a NET_REFERRER_*; 0: none), with the rules it carries (bind_navigation_rules; NULL: none)
 * and what a form posts with it (NULL: nothing).
 */
static int
remote_navigate_self(
	struct view_remote *remote,
	const char *url,
	int replace,
	const struct bind_origin *initiator,
	const char *referrer,
	int referrer_policy,
	const char *rules,
	const struct bind_post *post)
{
	struct remote_up up;
	struct wb_buffer path;
	int error;

	/* A page that is not a local file opens no local file. */
	if (!page_may_open(remote->own->base, url))
		return EACCES;

	/* Resolved against the page's location. */
	wb_buffer_init(&path);
	error = page_resolve_document(remote->own->base, url, &path);
	if (error != 0) {
		wb_buffer_release(&path);
		return error;
	}

	/* To the parent's agent. */
	memset(&up, 0, sizeof(up));
	up.kind = REMOTE_UP_NAVIGATE;
	up.target = BIND_REMOTE_CHILD;
	up.replace = replace;
	bind_tape_init(&up.tape);
	up.url = remote_strdup(wb_buffer_string(&path), path.length);
	wb_buffer_release(&path);
	if (initiator == NULL)
		initiator = &remote->own->origin;
	up.origin = remote_strdup(initiator->text, strlen(initiator->text));
	up.referrer = referrer != NULL ? remote_strdup(referrer, strlen(referrer)) : NULL;
	up.referrer_policy = referrer_policy;
	up.rules = rules != NULL ? remote_strdup(rules, strlen(rules)) : NULL;
	error = remote_up_post(&up, post);
	if (error != 0 || up.url == NULL || up.origin == NULL || (referrer != NULL && up.referrer == NULL) || (rules != NULL && up.rules == NULL)) {
		remote_up_free(&up);
		return ENOMEM;
	}
	return remote_up(remote, &up);
}

/*
 * Lays out, paints and commits a frame's page when it changed or its
 * parent gave it another size (its parent's runner sees the change at its
 * next round: the drawing is woken).
 */
static void
remote_commit(
	struct view_remote *remote)
{
	struct view_remotes *remotes;
	struct paint_scene *made;
	struct paint_scene *old;
	struct page *page;
	uint64_t committed;
	layout_unit scroll_x;
	layout_unit scroll_y;
	float zoom;
	int width;
	int height;
	int screen_width;
	int screen_height;
	int changed;
	int needs_paint;
	int stuck;
	int kept;
	int reframed;
	int judged;
	int error;

	/* The size its parent gives.  A view that is not seen commits no new scene. */
	page = remote->own;
	if (page == NULL || page->background)
		return;
	remotes = remote->remotes;
	wb_mutex_lock(&remotes->lock);

	zoom = remote->zoom > 0.0f ? remote->zoom : 1.0f;
	width = remote->width > 0 ? remote->width : (int)(REMOTE_DEFAULT_WIDTH * zoom + 0.5f);
	height = remote->height > 0 ? remote->height : (int)(REMOTE_DEFAULT_HEIGHT * zoom + 0.5f);
	screen_width = remote->screen_width;
	screen_height = remote->screen_height;

	/*
	 * A try takes the drawing's readiness: one that makes no scene (a failure, a page not painted yet) waits for
	 * the next present before the round ends early for its change again.  One that finds nothing new keeps it.
	 */
	committed = remote->presents_committed;
	remote->presents_committed = remotes->presents;

	wb_mutex_unlock(&remotes->lock);

	/* The PDF viewers of its frames first, the page as it was. */
	page_pdf_frame(page);

	/* Laid out again when the page or its size changed, painted again when it shows otherwise (or its scene renewed). */
	made = NULL;
	changed = width != remote->laid_width || height != remote->laid_height || zoom != remote->laid_zoom ||
	    screen_width != remote->laid_screen_width || screen_height != remote->laid_screen_height || page_needs_layout(page);
	/* A view transition follows a layout a script forced. */
	if (!changed)
		changed = page_view_transition_follow(page);
	if (changed) {
		/*
		 * The zoom first: the viewport is given in device pixels, which it counts in CSS pixels.  The screen is told only when it
		 * changed (telling it walks the frames inside, and a layout for any other change, an animation's, runs at each frame).
		 */
		page_set_device_scale(page, (double)zoom);
		if (screen_width != remote->laid_screen_width || screen_height != remote->laid_screen_height)
			page_set_screen(page, screen_width, screen_height);
		page_set_viewport(page, width, height);
		error = page_open_fonts(page, page->font_paths);
		if (error == 0)
			error = page_layout(page, width, height);
		if (error == 0) {
			/* Judges the elements with content-visibility auto not judged yet, and lays out again with the content of the near ones. */
			judged = page_auto_judge(page, 1);
			if (judged) {
				/* The layout keeps the scroll where it was in the content. */
				error = page_layout(page, width, height);
			}
		}

		/* A box a view transition shows that this layout gave another size or place: laid out once more, for the tree of the transition. */
		if (error == 0 && page_view_transition_follow(page))
			error = page_layout(page, width, height);

		/* The scroll stays inside the new document, and the boxes that stay with the viewport sit for it. */
		stuck = 0;
		if (error == 0) {
			page_scroll_keep(page);
			stuck = page_sticky_sync(page, layout_place_from_px((float)page->scroll_y));
		}
		kept = 0;
		reframed = 0;
		if (error == 0 && !stuck && page_paint_kept(page)) {
			/* The layout stood as it was: the list, or the scene made of it, is the page's still. */
			page_paint_skip(page);
			kept = page->paint_taken && remote->scene != NULL && remote->scene_generation == page->paint_generation;
		} else if (error == 0) {
			/* Only boxes that turned, or frames inside, moved on: the scene is made again with them; else the list is painted. */
			if (!stuck)
				reframed = remote_reframe_scene(remote, &made);
			if (!reframed)
				error = page_paint(page);
		}
		if (error != 0)
			return;
		remote->laid_width = width;
		remote->laid_height = height;
		remote->laid_zoom = zoom;
		remote->laid_screen_width = screen_width;
		remote->laid_screen_height = screen_height;
		if (kept || (reframed && made == NULL))
			changed = 0;
	} else {
		/* The boxes that stay with the viewport move with the scroll, and the list is painted again with them. */
		stuck = page_sticky_sync(page, layout_place_from_px((float)page->scroll_y));
		needs_paint = page_needs_paint(page);
		if (needs_paint && !stuck) {
			/* Only boxes that turned, or frames inside, moved on: the scene is made again with them. */
			reframed = remote_reframe_scene(remote, &made);
			if (reframed) {
				needs_paint = 0;
				if (made != NULL)
					changed = 1;
			}
		}
		if (needs_paint && !stuck && remote->scene != NULL && remote->scene_generation == page->paint_generation && page_paint_pixels_only(page) &&
		    paint_scene_renew(remote->scene, &page->text, &made) == 0) {
			/* A renewal that found no picture changed keeps the scene as it is. */
			needs_paint = 0;
			if (made != NULL) {
				page_paint_pixels_taken(page);
				page_paint_timing_record(page, &made->list);
				changed = 1;
			} else {
				page_paint_pixels_same(page);
			}
		}
		if (needs_paint || stuck) {
			error = page_paint(page);
			if (error != 0)
				return;
			changed = 1;
		}
	}

	/* The PDF viewers again, over what was painted: the tiles of a new list are asked. */
	page_pdf_frame(page);

	/* Checks a cached scene when a hidden remote document or child frame becomes visible, or an unrecorded remote scrolls. */
	scroll_x = layout_place_from_px((float)page->scroll_x);
	scroll_y = layout_place_from_px((float)page->scroll_y);
	if (!changed && remote->scene != NULL &&
	    (page->paint_skipped_hidden ||
	     page->frame_paint_skipped_hidden ||
	     (page->window != NULL && !page->window->detached && !page->window->paint_recorded &&
	      (scroll_x != remote->scroll_x || scroll_y != remote->scroll_y)))) {
		page_paint_timing_record(page, &remote->scene->list);
	}

	/* A scroll alone moves the scene the frame has: nothing is laid out or painted for it. */
	if (!changed && remote->scene != NULL && (scroll_x != remote->scroll_x || scroll_y != remote->scroll_y)) {
		wb_mutex_lock(&remotes->lock);

		remote->presents_committed = remotes->presents;
		remote->scroll_x = scroll_x;
		remote->scroll_y = scroll_y;

		wb_mutex_unlock(&remotes->lock);

		/* The drawing shows it there. */
		view_front_wake_drawing(view_front_of(remotes->view));
		return;
	}

	/* Keeps the scene the last paint made while nothing changed; an animation frame that waits then has its chance a frame's time later (no present comes for it). */
	if (!changed && remote->scene != NULL) {
		remote->presents_committed = committed;
		if (remote->frame_tick_ns == 0 && remote_frames_waiting(remote))
			remote->frame_tick_ns = wb_os_monotonic_ns() + REMOTE_FRAME_NS;
		return;
	}
	if (made == NULL) {
		if (!page->painted)
			return;
		if (page->paint_taken) {
			error = page_paint(page);
			if (error != 0)
				return;
		}

		/* The scene, in place of the last one; the page's list is empty from here on, made into it or not. */
		error = paint_scene_make(&page->paint, &page->text, &made);
		page->paint_taken = 1;
		if (error != 0)
			return;
	}
	wb_mutex_lock(&remotes->lock);

	old = remote->scene;
	remote->scene = made;
	remote->scene_generation = page->paint_generation;
	remote->presents_committed = remotes->presents;
	remote->scroll_x = scroll_x;
	remote->scroll_y = scroll_y;

	wb_mutex_unlock(&remotes->lock);
	paint_scene_release(old);

	/* The drawing shows it. */
	view_front_wake_drawing(view_front_of(remotes->view));
}

/*
 * Makes a frame's scene again with the maps of the groups of its boxes that turned, and the documents of its own frames painted
 * anew, when they are all that changed since its page's list went into the scene (page_paint_reframe), as the view's scene is
 * (view_reframe_scene).  *made is the new scene, or NULL when the one the frame has stands.  Reports whether it did.
 */
static int
remote_reframe_scene(
	struct view_remote *remote,
	struct paint_scene **made)
{
	struct page *page;
	int reframable;
	int pixels;
	int error;

	/* Only the scene of the page's list, which only its boxes or frames moved on from. */
	*made = NULL;
	page = remote->own;
	if (remote->scene == NULL || remote->scene_generation != page->paint_generation)
		return 0;
	reframable = page_paint_reframable(page);
	if (!reframable)
		return 0;
	error = page_paint_reframe(page, remote->scene, made);
	if (error != 0)
		return 0;
	if (*made != NULL)
		return 1;

	/* The scene stands, but for the pixels of pictures that came since, which are renewed into it. */
	pixels = page_paint_pixels_only(page);
	if (!pixels)
		return 1;
	error = paint_scene_renew(remote->scene, &page->text, made);
	if (error != 0)
		return 0;
	if (*made != NULL) {
		page_paint_pixels_taken(page);
		page_paint_timing_record(page, &(*made)->list);
	} else {
		page_paint_pixels_same(page);
	}

	/* Succeeded: the scene is made, or stands. */
	return 1;
}

/* When a frame's next timer, image, script that was prepared, picture or media is due on the monotonic clock (UINT64_MAX: none). */
static uint64_t
remote_deadline(
	struct view_remote *remote)
{
	double due;
	double wait;
	uint64_t now;
	uint64_t media_ns;
	uint64_t paste_ns;
	uint64_t timer_ns;
	int64_t now_us;
	int media;
	int ready;
	int timer;

	/* Without a page, none; with work due now, now. */
	if (remote->own == NULL)
		return UINT64_MAX;
	now = wb_os_monotonic_ns();
	ready = page_images_ready(remote->own);
	if (ready)
		return now;
	ready = page_scripts_prepared_ready(remote->own);
	if (ready)
		return now;
	ready = bind_navigation_pending(remote->own->window);
	if (ready)
		return now;

	/* A playing video's next picture, or a media element's choice of a resource. */
	media_ns = UINT64_MAX;
	media = page_media_timeout(remote->own);
	if (media >= 0)
		media_ns = now + (uint64_t)media * 1000000ULL;

	/* A canvas's spare that may go. */
	media = page_canvas_timeout(remote->own);
	if (media >= 0 && now + (uint64_t)media * 1000000ULL < media_ns)
		media_ns = now + (uint64_t)media * 1000000ULL;

	/* A PDF viewer's zoom that has to rest before its tiles are asked. */
	media = page_pdf_timeout(remote->own);
	if (media >= 0 && now + (uint64_t)media * 1000000ULL < media_ns)
		media_ns = now + (uint64_t)media * 1000000ULL;

	/* The rooms kept for the next scenes, once nothing moves. */
	media = paint_scene_spare_timeout(remote->scene);
	if (media >= 0 && now + (uint64_t)media * 1000000ULL < media_ns)
		media_ns = now + (uint64_t)media * 1000000ULL;

	/* Fallback wakeup for a paste whose answer has not arrived yet. */
	if (remote->paste_serial != 0) {
		now_us = wb_stats_now_us();
		if (now_us >= remote->paste_due_us)
			return now;
		paste_ns = now + (uint64_t)(remote->paste_due_us - now_us) * 1000ULL;
		if (paste_ns < media_ns)
			media_ns = paste_ns;
	}

	/* The page's next timer, and the sooner of the two. */
	timer = page_next_timer(remote->own, &due);
	if (!timer)
		return media_ns;
	wait = due - remote_time(remote);
	if (wait <= 0.0)
		return now;
	if (wait > 3600000.0)
		wait = 3600000.0;
	timer_ns = now + (uint64_t)(wait * 1000000.0);
	return timer_ns < media_ns ? timer_ns : media_ns;
}

/* The page's clock of a frame, in milliseconds since its page was made. */
static double
remote_time(
	const struct view_remote *remote)
{
	/* The monotonic clock less the page's start, to a tenth of a millisecond. */
	return (double)((wb_os_monotonic_ns() - remote->epoch_ns) / 100000U) / 10.0;
}

/* Tells the frame's proxies how many frames its window has now (their window.length); on the frame's thread. */
static void
remote_note_frames(
	struct view_remote *remote)
{
	const struct dom_document *document;
	int count;

	/* Nothing for a frame that shows no document. */
	if (remote->own == NULL)
		return;

	/* The count told stays while the page's iframes are the ones it was counted of: a message costs no walk then. */
	document = remote->own->document;
	if (remote->counted_documents == remote->documents && remote->counted_embeds == document->embed_generation)
		return;
	remote->counted_documents = remote->documents;
	remote->counted_embeds = document->embed_generation;

	/* The count, which the proxies of the frame read under the frames' lock. */
	count = (int)bind_window_frame_count(remote->own->window);
	wb_mutex_lock(&remote->remotes->lock);

	remote->frames_count = count;

	wb_mutex_unlock(&remote->remotes->lock);
}

/* Lets go of a hold on a frame; the last frees it (its inbox, its scene, its lock). */
static void
remote_release(
	struct view_remote *remote)
{
	struct remote_entry *entry;
	unsigned refs;
	size_t index;

	/* Held by others still. */
	refs = portable_atomic_sub_fetch(&remote->refs, 1U, PORTABLE_ACQ_REL);
	if (refs != 0U)
		return;

	/* Everything it holds. */
	for (index = 0; index < remote->inbox.count; index++) {
		entry = wb_vector_at(&remote->inbox, index);
		remote_entry_free(entry);
	}
	for (index = 0; index < remote->paste_held.count; index++) {
		entry = wb_vector_at(&remote->paste_held, index);
		remote_entry_free(entry);
	}

	/* Releases the table of the entries, the lists of the frames it names, and what it holds of its parent's. */
	wb_vector_release(&remote->inbox);
	wb_vector_release(&remote->paste_held);
	free(remote->text.text);
	wb_vector_release(&remote->parent_slots);
	wb_vector_release(&remote->top_slots);
	paint_scene_release(remote->scene);
	bind_frame_tally_release(remote->tally);
	bind_session_release(remote->session);
	wb_cond_destroy(&remote->answered);
	wb_mutex_destroy(&remote->lock);
	free(remote);
}

/* Whether the program has authenticators, for a frame's page. */
static int
remote_authenticator_available(
	void *context)
{
	struct view_remote *remote;

	remote = context;
	return view_authenticator_offered(remote->remotes->view);
}

/*
 * Hands a request of a frame's window to the program (on the frame's thread): it gets a number of the view's and the
 * frames keep who asked, then the program is told with no lock held.
 */
static int
remote_authenticator_start(
	void *context,
	struct bind_window *window,
	struct browser_authenticator_request *request)
{
	struct view_remote *remote;
	struct view_remotes *remotes;
	struct remote_authentication *asked;
	int offered;

	remote = context;
	remotes = remote->remotes;
	offered = view_authenticator_offered(remotes->view);
	if (!offered)
		return ENOTSUP;

	/* Who asked, under a number of the view's. */
	asked = calloc(1, sizeof(*asked));
	if (asked == NULL)
		return ENOMEM;
	asked->id = view_authenticator_number(remotes->view);
	asked->remote = remote->number;
	asked->window = window;
	request->id = asked->id;

	/* In the list before the program hears of it, so that its answer finds it. */
	wb_mutex_lock(&remotes->lock);

	asked->next = remotes->authentications;
	remotes->authentications = asked;

	wb_mutex_unlock(&remotes->lock);
	view_authenticator_tell(remotes->view, request);
	return 0;
}

/* A request of a frame's window is over without an answer (on the frame's thread): the program is told. */
static void
remote_authenticator_cancel(
	void *context,
	struct bind_window *window,
	uint64_t id)
{
	struct browser_authenticator_request request;
	struct view_remote *remote;
	struct remote_authentication *asked;

	UNUSED_PARAMETER(window);

	/* A request the program answered already is not told of. */
	remote = context;
	asked = remote_authentication_take(remote->remotes, id);
	if (asked == NULL)
		return;
	free(asked);

	/* The program is told the request is over. */
	memset(&request, 0, sizeof(request));
	request.id = id;
	request.operation = BROWSER_AUTHENTICATOR_CANCEL;
	view_authenticator_tell(remote->remotes->view, &request);
}

/* Takes a request out of the frames' list (NULL when there is none of that number). */
static struct remote_authentication *
remote_authentication_take(
	struct view_remotes *remotes,
	uint64_t id)
{
	struct remote_authentication **link;
	struct remote_authentication *asked;

	wb_mutex_lock(&remotes->lock);

	link = &remotes->authentications;
	while (*link != NULL && (*link)->id != id)
		link = &(*link)->next;
	asked = *link;
	if (asked != NULL)
		*link = asked->next;

	wb_mutex_unlock(&remotes->lock);
	return asked;
}

/*
 * Gives the window that asked its authenticator's answer (on the frame's thread, its task begun).  A request that is
 * over (its window went, or the page ended it) is out of the list, which only this thread takes from, so a window found
 * there is still there.
 */
static void
remote_authenticator_deliver(
	struct view_remote *remote,
	const struct remote_entry *entry)
{
	struct remote_authentication *asked;

	/* The window that asked, if it still waits. */
	asked = remote_authentication_take(remote->remotes, entry->serial);
	if (asked == NULL)
		return;
	(void)bind_webauthn_complete(asked->window, asked->id, entry->answer);
	free(asked);
}

/* Copies a set of clipboard forms into a heap-allocated structure owned by the caller. */
static int
remote_clipboard_data_copy(
	const struct bind_clipboard_data *data,
	struct bind_clipboard_data **copy)
{
	struct bind_clipboard_data *made;
	size_t index;
	int error;

	/* Allocates the copy structure. */
	*copy = NULL;
	made = malloc(sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	bind_clipboard_data_init(made);

	/* Duplicates each form within the clipboard size limit. */
	for (index = 0U; index < data->count; index++) {
		error = bind_clipboard_data_add(made,
						data->items[index].type,
						data->items[index].data,
						data->items[index].length);
		if (error != 0) {
			bind_clipboard_data_release(made);
			free(made);
			return error;
		}
	}

	/* Succeeded: transfers ownership of the copied forms to the caller. */
	*copy = made;
	return 0;
}

/* Queues a frame's clipboard write to the view's agent, replacing any pending write of the same frame. */
static int
remote_up_clipboard_write(
	struct view_remote *remote,
	struct remote_up *up)
{
	struct view_remotes *remotes;
	struct remote_up *queued;
	struct bind_clipboard_data *replaced;
	size_t index;
	int found;
	int error;

	/* Publishes unload-listener state before handing work to the view's agent. */
	cluster_note_hears(remote->home);

	/* Replaces a waiting write of this frame in place, or appends a new entry. */
	remotes = remote->remotes;
	up->remote = remote;
	replaced = NULL;
	found = 0;
	error = ENOENT;
	wb_mutex_lock(&remotes->lock);

	if (remote->attached) {
		for (index = 0U; index < remotes->up.count; index++) {
			queued = wb_vector_at(&remotes->up, index);
			if (queued->remote == remote &&
			    queued->kind == REMOTE_UP_CLIPBOARD &&
			    queued->op == REMOTE_CLIPBOARD_WRITE) {
				replaced = queued->data;
				queued->data = up->data;
				queued->cluster = up->cluster;
				up->data = NULL;
				found = 1;
				error = 0;
				view_frames_ring(remotes->frames, queued->runner);
				break;
			}
		}

		if (!found) {
			up->runner = NULL;
			portable_atomic_fetch_add(&remote->refs, 1U, PORTABLE_RELAXED);
			error = wb_vector_push(&remotes->up, up);
			if (error != 0) {
				portable_atomic_fetch_sub(&remote->refs, 1U, PORTABLE_RELAXED);
			} else {
				view_frames_ring(remotes->frames, up->runner);
			}
		}
	}

	wb_mutex_unlock(&remotes->lock);

	/* Releases any superseded write's forms outside the lock. */
	if (replaced != NULL) {
		bind_clipboard_data_release(replaced);
		free(replaced);
	}

	/* Frees the unqueued entry on failure. */
	if (error != 0) {
		up->remote = NULL;
		remote_up_discard(remotes, up);
		return error;
	}

	/* Succeeded: the write waits in the upward queue. */
	return 0;
}

/* Executes a clipboard shortcut key on a frame's page. */
static void
remote_clipboard_key(
	struct view_remote *remote,
	const struct remote_entry *entry,
	int command,
	uint32_t modifiers)
{
	struct remote_up up;
	uint64_t serial;
	int64_t due_us;
	int spent;
	int wanted;
	int letter;
	int error;

	/* A key pressed anew outside a drain asks again after an unanswered paste. */
	if (!entry->repeat && !remote->paste_draining)
		remote->paste_lost = 0;

	/* Select-all, copy, and cut are carried out through the page's clipboard command path. */
	if (command != BIND_CLIPBOARD_PASTE) {
		(void)page_clipboard_command(remote->own, command);
		return;
	}

	/* Drops key repeats once a paste waited or timed out. */
	if (entry->repeat &&
	    (remote->paste_serial != 0 ||
	     remote->paste_draining ||
	     remote->paste_lost))
		return;

	/* Drops pastes past the shared wait window while draining held inputs. */
	spent = remote_paste_spent(remote);
	if (spent)
		return;

	/* Reads the clipboard only when a listener, control, or editing host accepts a paste. */
	wanted = PAGE_CLIPBOARD_WANTS_NOTHING;
	error = page_clipboard_wants_paste(remote->own, &wanted);
	if (error != 0 || wanted == PAGE_CLIPBOARD_WANTS_NOTHING)
		return;

	/* Ctrl+Shift+V requests plain text alone. */
	letter = page_key_letter(entry->key, entry->code);
	if (letter == 'v' && (modifiers & BROWSER_MOD_SHIFT) != 0U)
		wanted = PAGE_CLIPBOARD_WANTS_TEXT;

	/* Pins the focused document on the frame's page until the clipboard answer arrives. */
	error = page_clipboard_expect(remote->own);
	if (error != 0)
		return;

	/* Reuses the first paste's deadline while draining held inputs, or starts one wait window anew. */
	due_us = remote->paste_due_us;
	if (!remote->paste_draining)
		due_us = wb_stats_now_us() + CLIPBOARD_WAIT_US;

	/* Assigns a non-zero paste serial and asks the view's thread to read the clipboard. */
	serial = ++remote->paste_last;
	if (serial == 0)
		serial = ++remote->paste_last;
	memset(&up, 0, sizeof(up));
	up.kind = REMOTE_UP_CLIPBOARD;
	up.target = BIND_REMOTE_TOP;
	up.op = REMOTE_CLIPBOARD_READ;
	up.cluster = remote->home->number;
	up.serial = serial;
	up.a = (uint32_t)wanted;
	up.due_us = due_us;
	bind_tape_init(&up.tape);
	error = remote_up(remote, &up);
	if (error != 0) {
		page_clipboard_drop(remote->own);
		return;
	}

	/* Marks the paste as waiting so subsequent user inputs are held in order until it finishes. */
	remote_paste_wait(remote, serial, due_us);
}

/* Reports whether held inputs have used up their shared paste wait window. */
static int
remote_paste_spent(
	const struct view_remote *remote)
{
	int64_t now_us;

	/* Only pastes started while draining held inputs share the earlier deadline. */
	if (!remote->paste_draining)
		return 0;

	/* Once an answer timed out, no further held paste asks the program again. */
	if (remote->paste_lost)
		return 1;

	/* Checks whether the first paste's deadline has already elapsed. */
	now_us = wb_stats_now_us();
	if (now_us >= remote->paste_due_us)
		return 1;

	/* Time remains in the shared wait window. */
	return 0;
}

/* Marks a paste as waiting, preserving the first deadline when started during a drain. */
static void
remote_paste_wait(
	struct view_remote *remote,
	uint64_t serial,
	int64_t due_us)
{
	/* Stores the active serial and refreshes the deadline only outside a drain. */
	remote->paste_serial = serial;
	if (!remote->paste_draining)
		remote->paste_due_us = due_us;
}

/* Reports whether an inbox entry is a mouse or tap press that expects a focus response when dropped. */
static int
remote_entry_is_press(
	const struct remote_entry *entry)
{
	int order;

	/* Checks mouse button press. */
	if (entry->kind == REMOTE_ENTRY_POINTER) {
		order = strcmp(entry->type, "mousedown");
		if (order == 0)
			return 1;
		return 0;
	}

	/* Checks touch tap press. */
	if (entry->kind == REMOTE_ENTRY_TOUCH && entry->touch == VIEW_REMOTE_TAP_PRESS)
		return 1;

	/* Any other entry does not expect a press focus decline. */
	return 0;
}

/* Reports whether an inbox entry must be held while a paste waits for the program's answer. */
static int
remote_paste_holds(
	const struct remote_entry *entry)
{
	int order;

	/* Keyboard, IME text, and touch entries are held in arrival order. */
	if (entry->kind == REMOTE_ENTRY_KEY ||
	    entry->kind == REMOTE_ENTRY_TEXT ||
	    entry->kind == REMOTE_ENTRY_TOUCH)
		return 1;

	/* Pointer entries other than mousemove are held so clicks and releases stay ordered. */
	if (entry->kind == REMOTE_ENTRY_POINTER) {
		order = strcmp(entry->type, "mousemove");
		if (order != 0)
			return 1;
	}

	/* Lifecycle, focus, messaging, scroll gesture, and clipboard entries run immediately. */
	return 0;
}

/* Marks a press against the current document element and appends an entry to paste_held. */
static int
remote_paste_push(
	struct view_remote *remote,
	struct remote_entry *entry)
{
	struct page_pointer pointer;
	int is_press;
	int error;

	/* Refuses the entry once the held-input queue reached its cap. */
	if (remote->paste_held.count >= REMOTE_PASTE_HELD_MAX)
		return ENOBUFS;

	/* Notes the element under a press so drain can verify it did not shift or disappear. */
	is_press = remote_entry_is_press(entry);
	if (is_press && remote->own != NULL) {
		pointer = entry->pointer;
		remote_pointer_place(remote->own, &pointer);
		error = page_press_mark(remote->own, pointer.x, pointer.y, &entry->press_mark);
		if (error != 0)
			return error;
	}

	/* Appends the entry, releasing its press mark if growing paste_held fails. */
	error = wb_vector_push(&remote->paste_held, entry);
	if (error != 0) {
		if (entry->press_mark != NULL && remote->own != NULL) {
			page_press_mark_free(remote->own, entry->press_mark);
			entry->press_mark = NULL;
		}
		return error;
	}

	/* Succeeded: paste_held now owns the entry and any press mark. */
	return 0;
}

/* Holds an input entry behind a waiting paste, or abandons the paste and flushes held entries on cap or OOM. */
static int
remote_paste_hold_entry(
	struct view_remote *remote,
	struct remote_entry *entry,
	int *dropped)
{
	int pushed;
	int stays;
	int is_press;

	/* Appends the entry when the held-input queue has room and marking succeeds. */
	*dropped = 0;
	pushed = remote_paste_push(remote, entry);
	if (pushed == 0)
		return 1;

	/* Abandons the waiting paste when held inputs exceed the cap or memory runs out, then flushes them. */
	remote_paste_drop(remote);
	remote_paste_drain(remote);

	/* Drops the incoming entry if draining left the frame ended, moved, or without a page. */
	stays = remote_stays(remote);
	if (!stays || remote->own == NULL) {
		if (entry->kind == REMOTE_ENTRY_TEXT)
			remote->text_done = entry->serial;
		is_press = remote_entry_is_press(entry);
		if (stays && remote->own == NULL && is_press)
			remote_focus_decline(remote, entry->serial);
		remote_entry_discard(remote->remotes, entry);
		*dropped = 1;
		return 0;
	}

	/* Holds behind a second paste started during the drain, or abandons it too if still full. */
	if (remote->paste_serial != 0) {
		pushed = remote_paste_push(remote, entry);
		if (pushed == 0)
			return 1;

		/* Gives up the newly started paste so the incoming entry runs in order without leaking. */
		remote_paste_drop(remote);
		remote_paste_drain(remote);

		/* Rechecks frame liveness after the second flush. */
		stays = remote_stays(remote);
		if (!stays || remote->own == NULL) {
			if (entry->kind == REMOTE_ENTRY_TEXT)
				remote->text_done = entry->serial;
			is_press = remote_entry_is_press(entry);
			if (stays && remote->own == NULL && is_press)
				remote_focus_decline(remote, entry->serial);
			remote_entry_discard(remote->remotes, entry);
			*dropped = 1;
			return 0;
		}
	}

	/* Succeeded: the caller runs the incoming entry immediately now that held entries are flushed. */
	return 0;
}

/* Verifies a held entry during drain, checking press marks and dropping orphaned releases or astray text. */
static int
remote_paste_should_run(
	struct view_remote *remote,
	struct remote_entry *held)
{
	struct page_pointer pointer;
	uint32_t button_bit;
	int is_press;
	int same;
	int order;

	/* Checks that a held mouse or tap press still lands on the same element noted at hold time. */
	is_press = remote_entry_is_press(held);
	button_bit = 1U << ((unsigned)held->pointer.button & 31U);
	if (is_press) {
		pointer = held->pointer;
		remote_pointer_place(remote->own, &pointer);
		same = page_press_marked(remote->own, held->press_mark, pointer.x, pointer.y);
		page_press_mark_free(remote->own, held->press_mark);
		held->press_mark = NULL;
		if (!same) {
			/* Records the dropped press so its release is skipped too. */
			if (held->kind == REMOTE_ENTRY_POINTER) {
				remote->paste_dropped |= button_bit;
			} else {
				remote->paste_tap_dropped |= button_bit;
			}

			/* Suppresses following text until another press succeeds, and declines focus. */
			remote->paste_astray = 1;
			remote_focus_decline(remote, held->serial);
			return 0;
		}

		/* Clears any prior dropped state for this button when the press matches. */
		if (held->kind == REMOTE_ENTRY_POINTER) {
			remote->paste_dropped &= ~button_bit;
		} else {
			remote->paste_tap_dropped &= ~button_bit;
		}

		/* Ends astray text suppression now that a press landed on its target. */
		remote->paste_astray = 0;
		return 1;
	}

	/* Skips a mouse release whose press was dropped, and resets drop masks on pointer cancel. */
	if (held->kind == REMOTE_ENTRY_POINTER) {
		order = strcmp(held->type, "mouseup");
		if (order == 0 && (remote->paste_dropped & button_bit) != 0U) {
			remote->paste_dropped &= ~button_bit;
			return 0;
		}

		/* A cancelled press clears all tracked dropped buttons. */
		order = strcmp(held->type, "cancel");
		if (order == 0) {
			remote->paste_dropped = 0U;
			remote->paste_tap_dropped = 0U;
			return 1;
		}
	}

	/* Skips a tap release whose tap press was dropped. */
	if (held->kind == REMOTE_ENTRY_TOUCH &&
	    held->touch == VIEW_REMOTE_TAP_RELEASE &&
	    (remote->paste_tap_dropped & button_bit) != 0U) {
		remote->paste_tap_dropped &= ~button_bit;
		return 0;
	}

	/* Drops keys and IME edits typed after a dropped press so they never land in the wrong element. */
	if (remote->paste_astray) {
		if (held->kind == REMOTE_ENTRY_KEY)
			return 0;

		/* Drops held compose and commit entries while still allowing composition finish. */
		if (held->kind == REMOTE_ENTRY_TEXT && held->op != VIEW_TEXT_FINISH)
			return 0;
	}

	/* Succeeded: the held entry may run. */
	return 1;
}

/* Cancels a pending paste on the frame's thread without discarding held inputs or the shared deadline. */
static void
remote_paste_drop(
	struct view_remote *remote)
{
	/* Clears the pending serial and releases the page's pinned paste target. */
	remote->paste_serial = 0;
	if (remote->own != NULL)
		page_clipboard_drop(remote->own);
}

/* Discards a pending paste and every input held behind it when leaving a document or ending the frame. */
static void
remote_paste_discard(
	struct view_remote *remote)
{
	struct remote_entry *entry;
	size_t index;
	int stays;
	int is_press;

	/* Clears the paste wait state, shared deadline, and dropped-press tracking first. */
	remote_paste_drop(remote);
	remote->paste_due_us = 0;
	remote->paste_dropped = 0U;
	remote->paste_tap_dropped = 0U;
	remote->paste_astray = 0;

	/* Nothing held to discard. */
	if (remote->paste_held.count == 0)
		return;

	/* Discards all held entries, releasing press marks and answering focus declines and text serials. */
	stays = remote_stays(remote);
	for (index = 0U; index < remote->paste_held.count; index++) {
		entry = wb_vector_at(&remote->paste_held, index);
		if (entry->press_mark != NULL && remote->own != NULL) {
			page_press_mark_free(remote->own, entry->press_mark);
			entry->press_mark = NULL;
		}

		/* Advances text_done, declines focus on held presses while staying, and frees the entry. */
		if (entry->kind == REMOTE_ENTRY_TEXT)
			remote->text_done = entry->serial;
		is_press = remote_entry_is_press(entry);
		if (stays && is_press)
			remote_focus_decline(remote, entry->serial);
		remote_entry_discard(remote->remotes, entry);
	}

	/* Empties the held-input vector once all entries are discarded. */
	wb_vector_clear(&remote->paste_held);
}

/* Runs held input entries in order after a paste finishes or times out, stopping if another paste starts. */
static void
remote_paste_drain(
	struct view_remote *remote)
{
	struct view_cluster *cluster;
	struct remote_entry held;
	struct remote_entry *left;
	struct vm_agent *agent;
	size_t index;
	size_t drop_index;
	size_t remaining;
	int stays;
	int is_press;
	int run_entry;

	/* Prevents nested drain loops. */
	if (remote->paste_draining || remote->paste_held.count == 0)
		return;
	cluster = remote->home;
	remote->paste_draining = 1;

	/* Executes held entries one task at a time until none remain or another paste begins waiting. */
	index = 0U;
	while (index < remote->paste_held.count) {
		if (remote->paste_serial != 0)
			break;
		stays = remote_stays(remote);
		if (!stays || remote->own == NULL) {
			for (drop_index = index; drop_index < remote->paste_held.count; drop_index++) {
				left = wb_vector_at(&remote->paste_held, drop_index);
				if (left->press_mark != NULL && remote->own != NULL) {
					page_press_mark_free(remote->own, left->press_mark);
					left->press_mark = NULL;
				}

				/* Updates text_done, declines focus on abandoned presses, and frees the entry. */
				if (left->kind == REMOTE_ENTRY_TEXT)
					remote->text_done = left->serial;
				is_press = remote_entry_is_press(left);
				if (stays && remote->own == NULL && is_press)
					remote_focus_decline(remote, left->serial);
				remote_entry_discard(remote->remotes, left);
			}
			index = remote->paste_held.count;
			break;
		}

		/* Takes the next held entry and updates text_done right before checking or executing text input. */
		held = *(struct remote_entry *)wb_vector_at(&remote->paste_held, index);
		index++;
		if (held.kind == REMOTE_ENTRY_TEXT)
			remote->text_done = held.serial;

		/* Skips presses whose target element changed, their paired releases, and astray text. */
		run_entry = remote_paste_should_run(remote, &held);
		if (!run_entry) {
			remote_entry_free(&held);
			continue;
		}

		/* Runs the held entry as one task of the frame's agent. */
		cluster_advance_time(cluster);
		agent = vm_heap_agent(remote->own->heap);
		vm_agent_task_begin(agent);
		if (held.kind == REMOTE_ENTRY_TEXT) {
			remote_text(remote, &held);
		} else {
			remote_input(remote, &held);
		}
		vm_agent_task_end(agent);
		remote_entry_free(&held);

		/* Settles cross-page work left in the cluster before the next held entry. */
		cluster_settle_owed(cluster);
		cluster_set_current(cluster, remote, 0);
	}

	/* Compacts any entries still waiting for a newly started paste, or clears the vector. */
	remaining = remote->paste_held.count - index;
	if (remaining > 0U && index > 0U) {
		memmove(wb_vector_at(&remote->paste_held, 0U),
			wb_vector_at(&remote->paste_held, index),
			remaining * sizeof(struct remote_entry));
	}

	/* Updates the remaining held count and clears the drain guard. */
	remote->paste_held.count = remaining;
	remote->paste_draining = 0;

	/* Resets dropped-press tracking once every held entry has drained without another waiting paste. */
	if (remaining == 0U && remote->paste_serial == 0) {
		remote->paste_dropped = 0U;
		remote->paste_tap_dropped = 0U;
		remote->paste_astray = 0;
	}
}

/* Applies a clipboard read answer when its serial matches the active paste; reports whether it matched. */
static int
remote_paste_answer(
	struct view_remote *remote,
	struct remote_entry *entry)
{
	struct view_cluster *cluster;
	struct vm_agent *agent;
	const struct bind_clipboard_data *pasted;

	/* Ignores late or unmatched answers. */
	if (entry->serial != remote->paste_serial)
		return 0;

	/* Clears the waiting serial while preserving the shared deadline for any paste started during drain. */
	cluster = remote->home;
	remote->paste_serial = 0;

	/* A timed-out paste marks the wait lost and leaves the page without a paste event. */
	if (entry->error == ETIMEDOUT) {
		remote->paste_lost = 1;
		page_clipboard_drop(remote->own);
		return 1;
	}

	/* Selects the returned forms to paste (NULL on error or empty clipboard). */
	pasted = NULL;
	if (entry->error == 0 && entry->clipboard != NULL && entry->clipboard->count != 0)
		pasted = entry->clipboard;

	/* Runs the paste in one task of the frame's agent. */
	cluster_advance_time(cluster);
	agent = vm_heap_agent(remote->own->heap);
	vm_agent_task_begin(agent);
	(void)page_clipboard_paste(remote->own, pasted);
	vm_agent_task_end(agent);

	/* Succeeded: the active paste was completed. */
	return 1;
}

/* Forwards the selected text a frame's page drags out to the view's agent (page_set_drag_text). */
static int
remote_drag_text(
	void *context,
	struct page *page,
	const struct bind_clipboard_data *data)
{
	struct view_remote *remote;
	struct remote_up up;
	struct bind_clipboard_data *copy;
	int error;

	UNUSED_PARAMETER(page);

	/* The forms, copied for the view's thread. */
	remote = context;
	copy = NULL;
	error = remote_clipboard_data_copy(data, &copy);
	if (error != 0)
		return error;

	/* Queued for the view's agent, which tells the program. */
	memset(&up, 0, sizeof(up));
	up.kind = REMOTE_UP_CLIPBOARD;
	up.target = BIND_REMOTE_TOP;
	up.op = REMOTE_CLIPBOARD_DRAG;
	up.cluster = remote->home->number;
	up.data = copy;
	bind_tape_init(&up.tape);
	error = remote_up(remote, &up);

	/* A frame taken off the page drags nothing. */
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	/* Succeeded: the text is on its way. */
	return 0;
}

/* Handles a clipboard write from a frame's page by forwarding it to the view's agent. */
static int
remote_clipboard_write(
	void *context,
	struct page *page,
	int writer,
	struct bind_window *window,
	const struct bind_clipboard_data *data,
	uint64_t *id)
{
	struct view_remote *remote;
	struct remote_up up;
	struct bind_clipboard_data *copy;
	const struct browser_clipboard_item *plain;
	struct wb_buffer cut_text;
	int error;

	UNUSED_PARAMETER(window);

	/* Refuses async script writes in cross-origin frames. */
	remote = context;
	*id = 0;
	if (writer == PAGE_CLIPBOARD_PROMISE)
		return ENOTSUP;

	/* Refuses writes when no clipboard callback was present at view creation (cached on view_remotes so teardown cannot race with this check). */
	if (remote->remotes->view == NULL || !remote->remotes->has_clipboard)
		return ENOTSUP;

	/* Retains a local copy of plain text for a cut before queueing the upward write. */
	wb_buffer_init(&cut_text);
	if (writer == PAGE_CLIPBOARD_CUT) {
		plain = bind_clipboard_data_find(data, bind_clipboard_types[BIND_CLIPBOARD_PLAIN]);
		if (plain != NULL) {
			error = wb_buffer_append(&cut_text, plain->data, plain->length);
			if (error != 0) {
				wb_buffer_release(&cut_text);
				return error;
			}
		}
	}

	/* Duplicates the clipboard forms for transfer to the view's thread. */
	copy = NULL;
	error = remote_clipboard_data_copy(data, &copy);
	if (error != 0) {
		wb_buffer_release(&cut_text);
		return error;
	}

	/* Queues the write to the view's agent, superseding any earlier pending write of this frame. */
	memset(&up, 0, sizeof(up));
	up.kind = REMOTE_UP_CLIPBOARD;
	up.target = BIND_REMOTE_TOP;
	up.op = REMOTE_CLIPBOARD_WRITE;
	up.cluster = remote->home->number;
	up.data = copy;
	bind_tape_init(&up.tape);
	error = remote_up_clipboard_write(remote, &up);
	if (error != 0) {
		wb_buffer_release(&cut_text);
		return error;
	}

	/* Completes a person-initiated cut immediately after queueing the write. */
	if (writer == PAGE_CLIPBOARD_CUT) {
		error = page_clipboard_cut_finish(page, wb_buffer_string(&cut_text), cut_text.length);
		wb_buffer_release(&cut_text);
		if (error != 0)
			return error;

		/* Succeeded: the cut was queued and removed from the page. */
		return 0;
	}

	/* Releases the unused cut buffer. */
	wb_buffer_release(&cut_text);

	/* Succeeded: the write was queued for the view's clipboard. */
	return 0;
}

/* Ignores promise-forget notifications since async clipboard promises are not started in remote frames. */
static void
remote_clipboard_forget(
	void *context,
	uint64_t id)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(id);
}

/* Refuses script-initiated clipboard reads in cross-origin frames. */
static int
remote_clipboard_read(
	void *context,
	struct page *page,
	struct bind_window *window,
	int all,
	uint64_t *id)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(page);
	UNUSED_PARAMETER(window);
	UNUSED_PARAMETER(all);

	/* Async script reads are not permitted here. */
	*id = 0;
	return ENOTSUP;
}

/* Reports clipboard read permission as denied for cross-origin frames. */
static int
remote_clipboard_read_state(
	void *context,
	struct page *page)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(page);

	/* Succeeded: cross-origin frames have no script read grant. */
	return BIND_CLIPBOARD_STATE_DENIED;
}

/* Copies a string of a length (NUL-terminated). */
static char *
remote_strdup(
	const char *text,
	size_t length)
{
	char *copy;

	/* The bytes and the end. */
	copy = malloc(length + 1U);
	if (copy == NULL)
		return NULL;
	memcpy(copy, text, length);
	copy[length] = '\0';
	return copy;
}

/*
 * postMessage of a top-level window to the window of another view: the message is queued in that window's row of the
 * registry, each message port it carries bridged to it (the tape is the callee's, released on either outcome).  Reports
 * 0, ENOENT (no such window for the sender), ENOBUFS (its queue is full) or ENOMEM.
 */
static int
remote_opener_post(
	struct view_remotes *remotes,
	struct bind_window *from,
	uint64_t number,
	struct bind_tape *tape,
	const char *target_origin,
	const char *origin)
{
	struct view_openers *openers;
	struct remote_up *up;
	struct opener_parcel parcel;
	uint64_t bytes;
	uint64_t *made;
	size_t count;
	size_t index;
	int error;

	/* Only the view's own top-level window reaches the windows of other views. */
	openers = view_openers_for(remotes->view, from);
	if (openers == NULL) {
		remote_drop_tape(remotes, tape);
		bind_tape_release(tape);
		bind_tape_init(tape);
		return ENOENT;
	}

	/* The message, as the queue keeps it: the tape is its own from now on. */
	up = calloc(1, sizeof(*up));
	if (up == NULL) {
		remote_drop_tape(remotes, tape);
		bind_tape_release(tape);
		bind_tape_init(tape);
		return ENOMEM;
	}
	up->kind = REMOTE_UP_MESSAGE;
	up->tape = *tape;
	bind_tape_init(tape);

	/* The sender's origin, and the one the message may go to. */
	up->origin = remote_strdup(origin, strlen(origin));
	if (up->origin == NULL) {
		remote_up_discard(remotes, up);
		free(up);
		return ENOMEM;
	}
	up->target_origin = remote_strdup(target_origin, strlen(target_origin));
	if (up->target_origin == NULL) {
		remote_up_discard(remotes, up);
		free(up);
		return ENOMEM;
	}

	/* The ports it carries are bridged to the window; the bridges' numbers are kept in case it does not go. */
	error = remote_bridge_tape(remotes, openers, number, &up->tape, &made, &count);
	if (error != 0) {
		remote_opener_free(up);
		if (error != ENOSPC)
			return error;
		bind_console(from, BIND_CONSOLE_ERROR, "A message to another window was dropped: it has too many message ports.");
		return 0;
	}

	/* What the registry counts of it against the window's queue. */
	bytes = (uint64_t)remote_tape_weight(&up->tape) + (uint64_t)strlen(up->origin) + (uint64_t)strlen(up->target_origin);
	if (bytes > (uint64_t)SIZE_MAX)
		bytes = (uint64_t)SIZE_MAX;
	memset(&parcel, 0, sizeof(parcel));
	parcel.bytes = (size_t)bytes;
	parcel.payload = up;
	parcel.release = remote_opener_free;

	/* The address the window's scripts left the page at, before whoever takes the message reads it. */
	view_opener_place_sent(remotes->view, from);

	/* The registry owns the payload now, whether it takes it or not. */
	error = opener_post(openers, remotes->frames, number, &parcel);
	if (error != 0) {
		for (index = 0; index < count; index++) {
			if (made[index] != 0U)
				remote_bridge_drop(remotes, made[index]);
		}
		free(made);
		return error;
	}
	free(made);

	/* Succeeded: the message is queued for the window. */
	return 0;
}

/*
 * A top-level window navigates the window of another view: the navigation, with what it carries of the asking document,
 * is left in that window's row of the registry, which judges who may move it (a newer one replaces one not taken yet).
 * Reports 0, ENOENT, EACCES, ENOBUFS or ENOMEM; a form's body that cannot go to url navigates nowhere (0).
 */
static int
remote_opener_navigate(
	struct view_remotes *remotes,
	struct bind_window *from,
	uint64_t number,
	const char *url,
	int replace)
{
	struct view_openers *openers;
	struct remote_up *up;
	struct opener_parcel parcel;
	uint64_t bytes;
	int error;

	/* Only the view's own top-level window reaches the windows of other views. */
	openers = view_openers_for(remotes->view, from);
	if (openers == NULL)
		return ENOENT;

	/* The navigation, as the registry keeps it. */
	up = calloc(1, sizeof(*up));
	if (up == NULL)
		return ENOMEM;
	error = remote_navigation_fill(from, url, replace, up);
	if (error != 0) {
		free(up);
		if (error == ECANCELED)
			return 0;
		return error;
	}

	/* What the registry counts of it, and whether its document may navigate no window but those it opened. */
	bytes = (uint64_t)strlen(up->url) + (uint64_t)strlen(up->origin) + (uint64_t)strlen(up->referrer) + (uint64_t)up->body_length;
	if (bytes > (uint64_t)SIZE_MAX)
		bytes = (uint64_t)SIZE_MAX;
	memset(&parcel, 0, sizeof(parcel));
	parcel.bytes = (size_t)bytes;
	parcel.confined = (from->sandbox & BIND_SANDBOX_NAVIGATION) != 0U;
	parcel.payload = up;
	parcel.release = remote_opener_free;

	/* The registry owns the payload now, whether it takes it or not. */
	error = opener_send(openers, remotes->frames, number, &parcel);
	if (error != 0)
		return error;

	/* Succeeded: the navigation waits for the window. */
	return 0;
}

/* The origin of a window as the registry compares it: a web origin's text, "file:", else an empty one (equal to none). */
static const char *
remote_opener_origin(
	const struct bind_window *from)
{
	const struct bind_origin *origin;

	/* The kind of the document's origin. */
	origin = bind_window_origin(from);
	if (origin->kind == BIND_ORIGIN_TUPLE)
		return origin->text;
	if (origin->kind == BIND_ORIGIN_FILE)
		return "file:";

	/* Succeeded: an opaque origin. */
	return "";
}

/* Navigates the page's window as a navigation another view's window left says (the task of the page is running). */
static int
remote_opener_arrive(
	struct page *page,
	const struct remote_up *up)
{
	struct bind_origin initiator;
	struct bind_post *post;
	int done;
	int error;

	/* The asking document's origin, and what a form posts. */
	remote_initiator(up->origin, &initiator);
	post = NULL;
	if (up->method != NULL) {
		post = bind_post_create(up->content_type, up->body, up->body_length);
		if (post == NULL)
			return ENOMEM;
	}

	/* A move to a fragment of the document loads nothing. */
	error = 0;
	done = 0;
	if (post == NULL)
		done = remote_top_fragment(page->window, up, &error);
	if (!done)
		error = bind_window_request_navigation(page->window, &initiator, up->referrer, up->referrer_policy, up->url, up->replace, up->rules, post);
	free(post);
	if (error != 0)
		return error;

	/* Succeeded: the window is on its way. */
	return 0;
}

/* Lets go of a parcel's payload, a queued entry with no frame (any thread). */
static void
remote_opener_free(
	void *payload)
{
	struct remote_up *up;

	/* Its strings and tape, then the entry. */
	up = payload;
	remote_up_free(up);
	free(up);
}

/* The bytes a tape holds: its items, their strings, blocks and pictures, at most SIZE_MAX. */
static size_t
remote_tape_weight(
	const struct bind_tape *tape)
{
	const struct bind_tape_item *item;
	uint64_t weight;
	size_t index;

	/* Each item, and what it holds outside itself. */
	weight = 0U;
	for (index = 0; index < tape->items.count; index++) {
		item = wb_vector_at(&tape->items, index);
		weight += sizeof(*item);
		if (item->units != NULL)
			weight += (uint64_t)item->length * 2U;
		if (item->type == BIND_TAPE_BYTES && item->bytes != NULL)
			weight += (uint64_t)item->length;
		if (item->bitmap != NULL)
			weight += (uint64_t)item->bitmap->width * (uint64_t)item->bitmap->height * 4U;
	}

	/* Saturated at the largest size. */
	if (weight > (uint64_t)SIZE_MAX)
		return SIZE_MAX;

	/* Succeeded: the bytes. */
	return (size_t)weight;
}

/* What a top-level window of the view asks of the window of another view a number names (op, a BIND_OPENER_). */
static int
remote_opener_ask(
	void *context,
	struct bind_window *from,
	int op,
	uint64_t number,
	struct wb_buffer *text,
	uint64_t *answer)
{
	struct view_remotes *remotes;
	struct view_openers *openers;
	int error;

	/* Only the view's own top-level window reaches them. */
	remotes = view_frames_remotes(context);
	openers = view_openers_for(remotes->view, from);
	if (openers == NULL)
		return ENOENT;

	/* The registry's answer. */
	error = 0;
	switch (op) {
	case BIND_OPENER_CLOSED:
		*answer = (uint64_t)opener_closed(openers, remotes->frames, number);
		break;
	case BIND_OPENER_MINE:
		*answer = (uint64_t)opener_is_mine(openers, remotes->frames, number);
		break;
	case BIND_OPENER_READ:
		*answer = opener_read(openers, remotes->frames);
		break;
	case BIND_OPENER_DISOWN:
		error = opener_disown(openers, remotes->frames, number);
		break;
	case BIND_OPENER_CLOSE:
		error = opener_close(openers, remotes->frames, number, remote_opener_origin(from));
		break;
	case BIND_OPENER_URL:
		error = opener_url(openers, remotes->frames, number, remote_opener_origin(from), text);
		break;
	default:
		error = ENOENT;
		break;
	}
	if (error != 0)
		return error;

	/* Succeeded: answered. */
	return 0;
}

/* Reserves the number of a new window a top-level window of the view opens and reaches (NULL registry: ENOENT). */
static int
remote_opener_reserve(
	void *context,
	struct bind_window *from,
	struct bind_open_ticket *ticket)
{
	struct view_remotes *remotes;
	struct view_openers *openers;
	uint64_t number;
	int error;

	/* Only the view's own top-level window reaches the windows of other views. */
	remotes = view_frames_remotes(context);
	openers = view_openers_for(remotes->view, from);
	if (openers == NULL)
		return ENOENT;

	/* A number in the window's group, given back to the instance when no window takes it. */
	number = 0U;
	error = opener_reserve(openers, remotes->frames, &number);
	if (error != 0)
		return error;
	ticket->number = number;
	ticket->drop = remote_opener_unreserve;
	ticket->context = view_instance_of(remotes->view);

	/* Succeeded: the number is the ticket's. */
	return 0;
}

/* Gives a reserved number back to its instance (any thread). */
static void
remote_opener_unreserve(
	void *context,
	uint64_t number)
{
	browser_open_drop(context, number);
}

/* How many bridges to other views' message ports the view has. */
size_t
view_remotes_bridges_count(
	struct view_frames *frames)
{
	struct view_remotes *remotes;
	size_t count;

	/* The table's size, under the lock. */
	remotes = view_frames_remotes(frames);
	if (remotes == NULL)
		return 0;
	wb_mutex_lock(&remotes->lock);

	count = remotes->bridges.count;

	wb_mutex_unlock(&remotes->lock);

	/* Succeeded: the count. */
	return count;
}

/* Ends the bridges whose page's end closed. */
void
view_remotes_bridges_round(
	struct view_frames *frames)
{
	struct view_remotes *remotes;
	struct view_openers *openers;
	struct remote_bridge *bridge;
	struct remote_ended told;
	struct remote_ended *ended;
	struct wb_vector gone;
	size_t index;
	int open;
	int waits;
	int error;

	/* The rows whose other end is closed and that have nothing left to send over. */
	remotes = view_frames_remotes(frames);
	if (remotes == NULL)
		return;
	wb_vector_init(&gone, sizeof(struct remote_ended));
	wb_mutex_lock(&remotes->lock);

	index = 0;
	while (index < remotes->bridges.count) {
		bridge = wb_vector_at(&remotes->bridges, index);
		open = view_ports_open_end(remotes->ports, bridge->end ^ 1U);
		waits = 1;
		if (!open)
			waits = remote_bridge_waits(remotes, bridge);
		if (waits) {
			index++;
			continue;
		}

		/* One that cannot be noted stays for the next round. */
		told.number = bridge->number;
		told.peer = bridge->peer;
		error = wb_vector_push(&gone, &told);
		if (error != 0) {
			index++;
			continue;
		}

		/* The last row takes this one's place. */
		remote_bridge_erase(remotes, bridge);
	}

	wb_mutex_unlock(&remotes->lock);

	/* The other sides are told, without the lock (the registry comes first in the order of the locks). */
	if (gone.count != 0U) {
		openers = view_instance_of(remotes->view)->openers;
		for (index = 0; index < gone.count; index++) {
			ended = wb_vector_at(&gone, index);
			remote_bridge_send(remotes, openers, ended->number, ended->peer, NULL);
		}
	}
	wb_vector_release(&gone);
}

/* Sends what waits for the view's bridges and ends them: the window goes. */
void
view_remotes_bridges_end(
	struct view_frames *frames)
{
	struct view_remotes *remotes;
	struct view_openers *openers;
	struct remote_bridge *bridge;
	struct remote_up *up;
	struct remote_up taken;
	struct bind_tape tape;
	uint64_t number;
	uint64_t peer;
	size_t index;
	int found;
	int has_held;

	/* The messages the queue holds for the bridges' ends go first, in order. */
	remotes = view_frames_remotes(frames);
	if (remotes == NULL)
		return;
	found = 1;
	while (found) {
		found = 0;
		wb_mutex_lock(&remotes->lock);

		for (index = 0; index < remotes->up.count; index++) {
			up = wb_vector_at(&remotes->up, index);
			if (up->kind != REMOTE_UP_PORT)
				continue;
			bridge = remote_bridge_find(remotes, 0U, up->port);
			if (bridge == NULL)
				continue;
			taken = *up;
			memmove(up, up + 1, (remotes->up.count - index - 1U) * sizeof(*up));
			remotes->up.count--;
			found = 1;
			break;
		}

		wb_mutex_unlock(&remotes->lock);
		if (found) {
			(void)remote_bridge_forward(remotes, taken.port, taken.seq, &taken.tape);
			remote_up_discard(remotes, &taken);
		}
	}

	/* Then what still waits for its turn, lowest first, and the end of each bridge. */
	openers = view_instance_of(remotes->view)->openers;
	found = 1;
	while (found) {
		found = 0;
		has_held = 0;
		wb_mutex_lock(&remotes->lock);

		if (remotes->bridges.count != 0U) {
			found = 1;
			bridge = wb_vector_at(&remotes->bridges, 0U);
			number = bridge->number;
			peer = bridge->peer;
			has_held = remote_bridge_take_held(bridge, 0, &tape);
			if (!has_held)
				remote_bridge_erase(remotes, bridge);
		}

		wb_mutex_unlock(&remotes->lock);
		if (!found)
			break;
		if (has_held)
			remote_bridge_send(remotes, openers, number, peer, &tape);
		else
			remote_bridge_send(remotes, openers, number, peer, NULL);
	}
}

/* Runs one parcel of the registry, a message or a navigation as a task of the page, a bridge's message without one. */
void
view_remotes_opener(
	struct view_frames *frames,
	struct page *page,
	struct opener_parcel *parcel)
{
	struct view_remotes *remotes;
	struct remote_up *up;
	struct vm_agent *agent;
	struct bind_remote_source source;

	/* A parcel that carries nothing asks nothing of the page. */
	up = parcel->payload;
	if (up == NULL)
		return;

	/* A bridge's message runs no script; the ports of a window's message get their bridges here before it is delivered. */
	remotes = view_frames_remotes(frames);
	if (parcel->kind == OPENER_PARCEL_PORT) {
		remote_bridge_receive(remotes, parcel->sender, up);
		return;
	}
	if (parcel->kind == OPENER_PARCEL_POST)
		remote_bridge_adopt(remotes, parcel->sender, &up->tape);

	/* The task of the page's window. */
	agent = vm_heap_agent(page->heap);
	vm_agent_task_begin(agent);

	/* A message, whose source is the sender's window as the registry numbers it (a failure drops this one alone). */
	if (parcel->kind == OPENER_PARCEL_POST) {
		memset(&source, 0, sizeof(source));
		source.kind = BIND_REMOTE_OPENER;
		source.number = parcel->sender;
		(void)bind_remote_deliver(page->window, &up->tape, up->origin, up->target_origin, &source);
	} else {
		/* A navigation another window left for this one (a failure leaves the window where it is). */
		(void)remote_opener_arrive(page, up);
	}

	vm_agent_task_end(agent);
}

/* The registry of locks of the windows of the view's agent: ENOENT before the view is told of. */
static int
remote_locks(
	void *context,
	const struct bind_lock_calls **calls,
	void **calls_context)
{
	struct view_remotes *remotes;

	remotes = view_frames_remotes(context);
	if (remotes == NULL || remotes->locks == NULL)
		return ENOENT;
	*calls = &remote_lock_calls;
	*calls_context = remotes;
	return 0;
}

/* The same for the windows of a frame of another agent. */
static int
child_locks(
	void *context,
	const struct bind_lock_calls **calls,
	void **calls_context)
{
	struct view_remote *remote;

	remote = context;
	if (remote->remotes->locks == NULL)
		return ENOENT;
	*calls = &remote_lock_calls;
	*calls_context = remote->remotes;
	return 0;
}

/* The calls of the registry, on the thread of the window that asks. */
static int
lock_call_request(
	void *context,
	struct bind_window *window,
	const struct bind_lock_request *request,
	uint64_t *serial)
{
	struct view_remotes *remotes;

	remotes = context;
	return view_locks_request(remotes->locks, remotes, window, request, serial);
}

static int
lock_call_release(
	void *context,
	struct bind_window *window,
	uint64_t serial)
{
	struct view_remotes *remotes;

	remotes = context;
	return view_locks_release(remotes->locks, remotes, window, serial);
}

static int
lock_call_abort(
	void *context,
	struct bind_window *window,
	uint64_t serial)
{
	struct view_remotes *remotes;

	remotes = context;
	return view_locks_abort(remotes->locks, remotes, window, serial);
}

static int
lock_call_query(
	void *context,
	const struct bind_origin *origin,
	struct bind_lock_info **list,
	size_t *count)
{
	struct view_remotes *remotes;

	remotes = context;
	return view_locks_query(remotes->locks, origin, list, count);
}

static void
lock_call_leave(
	void *context,
	struct bind_window *window)
{
	struct view_remotes *remotes;

	remotes = context;
	view_locks_leave(remotes->locks, remotes, window);
}

static int
lock_call_holds(
	void *context,
	struct bind_window *window)
{
	struct view_remotes *remotes;

	remotes = context;
	return view_locks_holds(remotes->locks, remotes, window);
}

/*
 * Sends the note of a lock request's news from an end of a window's pair to
 * its other end, the window's (the registry of locks holds its lock: the
 * frames' lock is taken after it).  Reports 0, ENOENT when the window's end
 * is gone.
 */
int
view_remotes_post_lock(
	struct view_remotes *remotes,
	uint64_t move,
	struct bind_tape *tape)
{
	int alive;

	wb_mutex_lock(&remotes->lock);
	alive = view_ports_open_end(remotes->ports, move ^ 1U);
	if (alive) {
		view_ports_send_last(remotes->ports, move, tape);

		/* A note that could not be queued closed the end: it is lost. */
		alive = view_ports_open_end(remotes->ports, move ^ 1U);
	}
	wb_mutex_unlock(&remotes->lock);

	/* A tape not taken is the caller's to release. */
	return alive ? 0 : ENOENT;
}
