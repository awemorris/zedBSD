/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Web browser engine as a component: libbrowser.
 *
 * The engine holds HTML, CSS, the layout, JavaScript, the DOM, the
 * network, the images and the drawing.  A program uses it through a
 * view: one browsing context (a tab's content), an opaque handle.
 * The program owns the window (if it has one), the Vulkan device, the
 * main loop and the user interface around the content; the engine
 * knows nothing of Wayland or of windows.  /usr/bin/browser is one such
 * program (its window and titlebar); a System Settings window or a
 * widget can be another.
 *
 * A view owns the page shown, the page being fetched, the session
 * history, the scroll, the page's clock and the loader of the
 * network.  The program makes it, gives it a size, loads a location,
 * calls browser_view_process when the view wakes it or its timeout
 * passes, and hears of what happened through callbacks.
 *
 * The network runs on the view's own threads, in the library (version
 * 3): the program never sees a socket or a descriptor.  When the
 * network (or a media engine) has news, the library calls the
 * program's wake function from one of its threads, once until the
 * program has called browser_view_process; the program only arranges
 * for that call to come soon from its own thread (a Keiland program
 * posts an event to its application).
 *
 * The page is laid out when something needs its boxes (a drawing, a
 * dump of the layout, the scroll, a click), not when it changes, so a
 * view that is only asked for its DOM never opens its fonts.  A
 * program without a window settles a view (browser_view_settle), then
 * draws it with the CPU (browser_view_draw_pixels) or dumps it
 * (browser_view_dump).
 *
 * With the GPU, the program lends the view its Vulkan device
 * (browser_view_set_gpu) and names an image of its own to draw into
 * (a browser_target: a swapchain image of a window, an offscreen
 * image).  The view either submits the drawing itself and waits for
 * it (browser_view_draw), or records it into the program's command
 * buffer (browser_view_record), which the program submits.  The view
 * makes and keeps a framebuffer for each image view it is given; the
 * program tells it to forget them (browser_view_release_targets)
 * before it destroys the images.  A program without a window can make
 * an offscreen image of the engine's (browser_offscreen) and read the
 * drawing back.
 *
 * Input: the program sends the pointer, the wheel, the keys and its
 * own focus in the view's pixels and the DOM's names of the keys
 * (browser_view_pointer_*, _wheel, _key, _focus); it turns its
 * device's codes into those names and keeps only its own shortcuts.
 * The page's scripts get the events first; unless they cancel them,
 * the view does the default actions: the wheel and the keys scroll
 * (the arrows, Page Up and Down, Space, Home, End), a click or Enter
 * on a link follows it, Tab moves the focus with its ring and scrolls
 * it into view, Alt+Left and Alt+Right (and the back and forward keys
 * and buttons) step through the history, F5 and Ctrl+R reload, and
 * Escape stops a load.
 *
 * A view is used from the thread that made it.  Callbacks run
 * synchronously inside the call that caused them; the wake function
 * alone is called from the library's threads.  A callback may inspect
 * browser_view_url, browser_view_title, browser_view_can_go,
 * browser_view_scroll_y, browser_view_gpu_failure and
 * browser_view_timeout.  It may operate on another view.  Changing,
 * drawing, laying out, processing or destroying the same view must
 * wait until the outer call has returned;
 * browser_view_document_height and browser_view_scroll_range may lay
 * it out.  Callback strings and query strings are borrowed: copy them
 * before keeping them beyond the callback or a later state-changing
 * call.  Fonts' paths and stack_base outlive the view;
 * callback/options structures are copied.
 *
 * Dimensions must be nonzero and fit INT_MAX.  Creation refuses
 * missing output/options or an unknown fetch policy with EINVAL and
 * leaves a valid output slot NULL.  Pixel drawing/readback require
 * non-NULL storage, a stride large enough for a full row and a
 * representable complete row span (EINVAL otherwise); the caller owns
 * enough bytes for that span.  GPU targets require non-NULL
 * image/image-view handles, a defined format and valid dimensions.
 * Complete recorded GPU work before changing pages, releasing targets
 * or reusing a view's renderer.  Destroy/set_gpu wait for the old
 * device's work.
 *
 * Every call that can fail
 * reports 0 or an errno value.
 *
 * Instances: a view belongs to an instance of the engine
 * (browser_instance), which holds what its views share and what it
 * remembers: the cookies, the HTTP cache and Web Storage.  The
 * program makes an instance with a storage backend
 * (<browser/storage.h>; the engine's files backend, or its own) to
 * keep them across runs, or without one to keep nothing; a view made
 * without an instance uses the process's default instance, which
 * keeps nothing beyond the process.  An instance and its views are
 * used from the thread that made the instance (the default instance's
 * views from one thread at a time).  Before any of it the program
 * gives the engine its threads (browser_threads_set).  Two instances
 * share nothing.  Memory the engine hands to the program (a dump's
 * text) is freed with browser_free, so a program built with another C
 * runtime than the engine's frees it in the engine's.
 *
 * A program that uses the engine keeps the LC_NUMERIC category of its
 * locale "C" (as a program starts): the engine reads and writes
 * numbers (CSS, JavaScript, the dumps) with the C library's
 * functions, which follow it.
 */

#ifndef _BROWSER_H_
#define _BROWSER_H_

#include <stddef.h>
#include <stdint.h>

#include <vulkan/vulkan.h>

#include <browser/storage.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The version of this interface.  A program puts it in the options of
 * each view it makes; a library of another version refuses the view
 * (ENOTSUP) rather than read options laid out differently.
 */
#define BROWSER_API_VERSION		28

/* What can be done now with the text where the menu is asked for (context_menu). */
#define BROWSER_EDIT_COPY		1U
#define BROWSER_EDIT_CUT		2U
#define BROWSER_EDIT_PASTE		4U
#define BROWSER_EDIT_SELECT_ALL		8U

/* A view, opaque to the program. */
struct browser_view;

/* An image of the page shown (browser_view_image_at, below). */
struct browser_image;

/* An instance of the engine: what its views share and what it remembers (cookies, the HTTP cache, Web Storage). */
struct browser_instance;

/*
 * The version of struct browser_threads.  A later version only adds
 * fields at the struct's end; browser_threads_set takes a table of this
 * version or an older one (reading only the fields that version has) and
 * refuses one of a later version or below 1 (ENOTSUP).
 */
#define BROWSER_THREADS_VERSION		1

/*
 * The program's threads, which the engine has its own threads made and
 * synchronized with: the engine decides which threads it has, how many,
 * their names and what runs on them, and never makes a thread itself.
 * Every call may be made from any thread, so the program's functions are
 * safe to call from several threads at once.
 *
 * - start: starts a thread named name (at most 15 bytes of ASCII; the
 *   program gives it to the system's thread if it can) with a stack of
 *   stack_size bytes (0 for the system's), running run(argument); it ends
 *   when run returns.  Sets *thread to the program's handle and returns 0,
 *   or EAGAIN or ENOMEM (the engine then does without the thread: the call
 *   that wanted it fails).
 * - join: waits until the thread ended and gives its handle back.  The
 *   engine joins every thread it started, exactly once, and never from the
 *   thread itself.
 * - is_current: whether the calling thread is the thread (1) or not (0).
 * - mutex_create, mutex_destroy, mutex_lock, mutex_unlock: a mutex that is
 *   not recursive.  create returns 0 or ENOMEM; the others cannot fail.
 * - cond_create, cond_destroy, cond_wait, cond_wait_for, cond_signal,
 *   cond_broadcast: a condition waited on under a mutex.  A wait may end
 *   without a signal (the engine checks what it waits for again);
 *   cond_wait_for waits at most so many milliseconds on a clock that only
 *   goes forward, and returns 0 or ETIMEDOUT.
 *
 * The engine needs no value of each thread's own and no call made once
 * from the program (it makes those with atomic operations), nor anything
 * about signals (its sockets never raise SIGPIPE).
 */
struct browser_threads {
	int version;
	void *context;
	int (*start)(void *context, const char *name, size_t stack_size, void (*run)(void *argument), void *argument, void **thread);
	void (*join)(void *context, void *thread);
	int (*is_current)(void *context, const void *thread);
	int (*mutex_create)(void *context, void **mutex);
	void (*mutex_destroy)(void *context, void *mutex);
	void (*mutex_lock)(void *context, void *mutex);
	void (*mutex_unlock)(void *context, void *mutex);
	int (*cond_create)(void *context, void **cond);
	void (*cond_destroy)(void *context, void *cond);
	void (*cond_wait)(void *context, void *cond, void *mutex);
	int (*cond_wait_for)(void *context, void *cond, void *mutex, uint32_t milliseconds);
	void (*cond_signal)(void *context, void *cond);
	void (*cond_broadcast)(void *context, void *cond);
};

/*
 * Gives the engine the program's threads, once in the process and before
 * any instance, view or offscreen image is made (the engine keeps a copy
 * of the table; its context must outlive the engine's use).  Returns 0,
 * EINVAL (NULL), ENOTSUP (a table of a version the engine does not know,
 * or missing a call) or EBUSY (the threads were given already).  An instance or a view made
 * before fails with ENOTSUP.
 */
int browser_threads_set(const struct browser_threads *threads);

/*
 * The version of struct browser_audio.  A later version only adds fields
 * at the struct's end; browser_audio_set takes a table of this version or
 * an older one (reading only the fields that version has) and refuses
 * one of a later version or below 1 (ENOTSUP).
 */
#define BROWSER_AUDIO_VERSION		1

/*
 * The program's sound output, which the engine plays the sound of every
 * page's <video> and <audio> through: the engine mixes all of them into
 * one stream of 16-bit signed samples, interleaved, and opens at most one
 * stream at a time.  A program without one (or whose open fails) has its
 * media play silent at the pace of the monotonic clock.
 *
 * Every call comes from one thread of the engine's (named browser-audio),
 * never from two at once, so the table needs no lock of its own.  open,
 * start and stop may wait (a sound service's answer): that holds up only
 * that thread, and the media's clocks go on meanwhile by the monotonic
 * clock.
 *
 * - open: opens a stream, stopped, of rate frames a second (48000) and
 *   channels channels (2).  Sets *stream to the program's handle and
 *   returns 0, or an errno value (no sound: the engine plays silent and
 *   tries again when sound is next wanted, not sooner than half a
 *   minute after).
 * - close: closes a stream; the handle is not used again.
 * - start, stop: the stream plays what it was written, or holds it.  0 or
 *   an errno value (which the engine notes and goes on).
 * - write: takes up to count frames and returns how many it took, 0 to
 *   count; it never waits.
 * - heard: the frames heard since the stream was opened: it never goes
 *   back and never passes what was written.  time_ns, when not NULL, gets
 *   the monotonic time it was reckoned at (0 when the program cannot
 *   tell); the engine reckons the position between its reads from it.
 * - consumed: the frames the device took from what was written since the
 *   open (what was written and not consumed waits in the stream); never
 *   less than heard.
 *
 * A stream whose sound service went keeps taking frames at its rate (a
 * silent sink), so that the engine's clock goes on.
 */
struct browser_audio {
	int version;
	void *context;
	int (*open)(void *context, unsigned rate, unsigned channels, void **stream);
	void (*close)(void *context, void *stream);
	int (*start)(void *context, void *stream);
	int (*stop)(void *context, void *stream);
	size_t (*write)(void *context, void *stream, const int16_t *frames, size_t count);
	uint64_t (*heard)(void *context, void *stream, int64_t *time_ns);
	uint64_t (*consumed)(void *context, void *stream);
};

/*
 * Gives the engine the program's sound output, once in the process and
 * before any instance, view or offscreen image is made (the engine keeps
 * a copy of the table; its context must outlive the engine's use).
 * Returns 0, EINVAL (NULL), ENOTSUP (a table of a version the engine does
 * not know, or missing a call) or EBUSY (a table was given already, or
 * the engine has begun to mix without one).
 */
int browser_audio_set(const struct browser_audio *audio);

/*
 * Gives the engine the user's language: a BCP 47 tag ("ja", "en-US") or
 * a POSIX locale name ("ja_JP.UTF-8"), once in the process and before any
 * instance, view or offscreen image is made.  Accept-Language,
 * navigator.language(s) and Intl's default locale follow it.  Without it
 * the engine takes the system's (LC_ALL, LC_MESSAGES, LANG; Windows: the
 * user's locale), else en-US.  Returns 0, EINVAL (NULL or not a language
 * tag) or EBUSY (given already, or the engine has read its language).
 */
int browser_language_set(const char *language);

/*
 * The program's wake (version 3): called from one of the library's threads
 * when the view has work for browser_view_process, once until the program
 * has called it.  It must not call into the view; it only makes the
 * program's own thread call browser_view_process soon.
 */
typedef void (*browser_wake)(void *context);

/*
 * What an instance is made with: the interface's version
 * (BROWSER_API_VERSION), its storage backend (its table and context, or
 * NULL to remember nothing; the context is the instance's from the
 * creation on, and the table's close frees it), and the bytes its
 * persistent HTTP cache may take (0 for 256 MiB).
 *
 * (BROWSER_API_VERSION 24: the options gained the downloads.)  download_folder
 * is the folder files are saved to (made when it is not there; NULL: nothing
 * is saved, and a response that would be saved is told on the console as
 * before).  download_wake, when not NULL, is called with download_wake_context
 * when the list of downloads changes (a download begins or ends, and while one
 * is written no more often than every quarter of a second), once until the
 * program has called browser_downloads_read; it comes from one of the
 * library's threads and must not call into the library, only make the
 * program's own thread read the list soon.
 */
struct browser_instance_options {
	int version;
	const struct browser_storage_calls *storage;
	void *storage_context;
	size_t cache_limit;
	const char *download_folder;
	browser_wake download_wake;
	void *download_wake_context;
};

/* How a download stands. */
enum browser_download_state {
	BROWSER_DOWNLOAD_GOING,
	BROWSER_DOWNLOAD_DONE,
	BROWSER_DOWNLOAD_FAILED,
	BROWSER_DOWNLOAD_CANCELED
};

/*
 * One download, as browser_downloads_read tells of it; the strings are valid
 * only during the call of each.
 */
struct browser_download {
	uint64_t id;
	enum browser_download_state state;
	const char *name;	/* until it ends, the name it is going to have */
	const char *path;	/* the file now (".part" while going); "" when it failed or was canceled */
	const char *origin;	/* "https://example.com", or ""; never the path or the query of the URL */
	uint64_t received;	/* the bytes written */
	uint64_t total;		/* 0 when not known */
	int error;		/* why it FAILED, an errno value */
};

/* Called once for each download by browser_downloads_read. */
typedef void (*browser_download_each)(void *context, const struct browser_download *download);

/* An offscreen image of the engine's own, opaque to the program. */
struct browser_offscreen;

/* How a load went, for the load callback. */
enum browser_load_state {
	BROWSER_LOAD_STARTED,
	BROWSER_LOAD_STOPPED,
	BROWSER_LOAD_FAILED,
	/* (BROWSER_API_VERSION 24) The load became a download; the page shown stays as it was. */
	BROWSER_LOAD_DOWNLOADED
};

/* What a link callback decides. */
enum browser_policy {
	BROWSER_POLICY_ALLOW,
	BROWSER_POLICY_DENY
};

/*
 * How a view fetches its http and https pages and images: the first page
 * at once and the rest without blocking (the default, a window's), every
 * page at once (the program waits in each load, and browser_view_settle
 * waits for what the page embeds), or every one without blocking, the first
 * page too (the program settles the view).
 */
enum browser_fetch {
	BROWSER_FETCH_DEFAULT,
	BROWSER_FETCH_AT_ONCE,
	BROWSER_FETCH_BACKGROUND
};

/* What browser_view_settle does besides the network and the timers: lay the page out and wait for its images. */
#define BROWSER_SETTLE_LAYOUT		0x01U

/* The text dumps of the page shown (the golden files of the tests are made of them). */
enum browser_dump {
	BROWSER_DUMP_DOM,
	BROWSER_DUMP_STYLE,
	BROWSER_DUMP_LAYOUT,
	BROWSER_DUMP_PAINT
};

/* The modifier keys an input says were held. */
#define BROWSER_MOD_SHIFT		0x01U
#define BROWSER_MOD_CTRL		0x02U
#define BROWSER_MOD_ALT			0x04U
#define BROWSER_MOD_META		0x08U

/* The DOM's numbers of the pointer's buttons (the back and forward buttons step through the history). */
#define BROWSER_BUTTON_PRIMARY		0
#define BROWSER_BUTTON_MIDDLE		1
#define BROWSER_BUTTON_SECONDARY	2
#define BROWSER_BUTTON_BACK		3
#define BROWSER_BUTTON_FORWARD		4

/* What the person asks of the program's history and bookmarks with a key (the library_ask callback). */
#define BROWSER_LIBRARY_HISTORY		1	/* Ctrl+H: show the history */
#define BROWSER_LIBRARY_ADD		2	/* Ctrl+D: bookmark the page */
#define BROWSER_LIBRARY_BOOKMARKS	3	/* Ctrl+Shift+O: show the bookmarks */
#define BROWSER_LIBRARY_BAR		4	/* Ctrl+Shift+B: show or hide the bar of bookmarks */

/*
 * The fonts a view draws with: paths of TrueType files for the sans-serif
 * text, the monospace text and the characters the two lack, and the
 * companions of the sans-serif font: its bold face and the monospaced
 * font of the signs it lacks (NULL for the system's defaults, the files
 * of the engine's data directory).  The strings must outlive the view.
 */
struct browser_fonts {
	const char *sans;
	const char *mono;
	const char *fallback;
	const char *bold;
	const char *fallback_mono;
};

/*
 * WebAuthn: a page's navigator.credentials.get and .create for a public
 * key credential, which the engine checks (the origin, the relying party's
 * ID, the frames' permissions, the client data) and the program carries
 * out on an authenticator (a security key, a platform's).  The engine
 * calls the authenticate callback with a request; the program answers with
 * browser_view_authenticator_answer, from inside the callback or later.
 * A program whose callback is NULL has no WebAuthn: the page sees no
 * PublicKeyCredential.  The environment variable BROWSER_WEBAUTHN_VIRTUAL=1
 * (for the tests) makes the engine answer every request itself, with a
 * software authenticator, and no callback is called.
 */

/* What a request asks (struct browser_authenticator_request's operation). */
enum browser_authenticator_operation {
	/* An assertion for a credential of the relying party (navigator.credentials.get). */
	BROWSER_AUTHENTICATOR_GET,
	/* A new credential (navigator.credentials.create). */
	BROWSER_AUTHENTICATOR_CREATE,
	/* The page ended the request of this id (abort, timeout, the page went): drop it; only id is set and no answer is wanted. */
	BROWSER_AUTHENTICATOR_CANCEL
};

/*
 * An option of CTAP2 the request sends or leaves out (the same values as
 * libpasskey's PK_REQ_*): unset (the option is not sent), true, false.
 */
enum browser_authenticator_option {
	BROWSER_AUTHENTICATOR_OPTION_FALSE = -1,
	BROWSER_AUTHENTICATOR_OPTION_UNSET = 0,
	BROWSER_AUTHENTICATOR_OPTION_TRUE = 1
};

/* What WebAuthn asks of user verification and of a resident key. */
enum browser_authenticator_requirement {
	BROWSER_AUTHENTICATOR_DISCOURAGED,
	BROWSER_AUTHENTICATOR_PREFERRED,
	BROWSER_AUTHENTICATOR_REQUIRED
};

/* The kind of authenticator the page asks for. */
enum browser_authenticator_attachment {
	BROWSER_AUTHENTICATOR_ATTACHMENT_ANY,
	BROWSER_AUTHENTICATOR_ATTACHMENT_PLATFORM,
	BROWSER_AUTHENTICATOR_ATTACHMENT_CROSS_PLATFORM
};

/* The attestation the page asks for. */
enum browser_authenticator_attestation {
	BROWSER_AUTHENTICATOR_ATTESTATION_NONE,
	BROWSER_AUTHENTICATOR_ATTESTATION_INDIRECT,
	BROWSER_AUTHENTICATOR_ATTESTATION_DIRECT,
	BROWSER_AUTHENTICATOR_ATTESTATION_ENTERPRISE
};

/* The transports of a credential descriptor or of an authenticator (bits). */
#define BROWSER_AUTHENTICATOR_TRANSPORT_USB		0x01U
#define BROWSER_AUTHENTICATOR_TRANSPORT_NFC		0x02U
#define BROWSER_AUTHENTICATOR_TRANSPORT_BLE		0x04U
#define BROWSER_AUTHENTICATOR_TRANSPORT_HYBRID		0x08U
#define BROWSER_AUTHENTICATOR_TRANSPORT_INTERNAL	0x10U

/* A credential the page names: its ID and the transports it was said to have (0: not said). */
struct browser_authenticator_credential {
	const unsigned char *id;
	size_t id_length;
	unsigned transports;
};

/*
 * A request for an authenticator.  Every pointer is valid during the call
 * only (a program that keeps the request copies it).
 *
 * - id: the request's number, which the answer and a cancel name.
 * - operation: get or create (or cancel, when only id is set).
 * - rp_id: the relying party's ID, an ASCII domain the engine checked
 *   against the page's origin; rp_name (create) its name or NULL.
 * - origin: the serialized origin of the page; top_origin the top-level
 *   page's origin when the page is in a frame of another origin, else NULL.
 * - client_data_json (client_data_json_length bytes) is the client data
 *   the engine made, and client_data_hash its SHA-256: the challenge of
 *   CTAP.
 * - credentials: get: the page's allowCredentials (none: any credential
 *   the authenticator keeps for the relying party); create:
 *   excludeCredentials.
 * - user_verification and resident_key are the page's requirements;
 *   user_verification_option and resident_key_option are the CTAP2
 *   options to send (user verification: required is true, discouraged is
 *   false, preferred is unset, which the program decides by the
 *   authenticator; resident key: required is true, discouraged is
 *   false, preferred is unset; for a get the resident key is unset).
 * - attachment, attestation: as asked.
 * - algorithms (create): the COSE algorithms in the page's order (-7, -8
 *   and -257 are always accepted; the list is never empty).
 * - user_id, user_name, user_display_name (create): the account.
 * - appid (get): the page's appid extension (a URL), or NULL.  An
 *   authenticator of U2F only (and an authenticator of CTAP2 that does not
 *   know the credential for rp_id) is asked for it with SHA-256(appid)
 *   as the application parameter.
 * - timeout_ms: the page's timeout, rounded as the engine does.
 * - credential_properties (create): the page asked for the credProps
 *   extension.
 */
struct browser_authenticator_request {
	uint64_t id;
	enum browser_authenticator_operation operation;
	const char *rp_id;
	const char *rp_name;
	const char *origin;
	const char *top_origin;
	int cross_origin;
	const unsigned char *client_data_json;
	size_t client_data_json_length;
	unsigned char client_data_hash[32];
	const struct browser_authenticator_credential *credentials;
	size_t credential_count;
	enum browser_authenticator_requirement user_verification;
	enum browser_authenticator_requirement resident_key;
	int user_verification_option;
	int resident_key_option;
	enum browser_authenticator_attachment attachment;
	enum browser_authenticator_attestation attestation;
	const int32_t *algorithms;
	size_t algorithm_count;
	const unsigned char *user_id;
	size_t user_id_length;
	const char *user_name;
	const char *user_display_name;
	const char *appid;
	uint32_t timeout_ms;
	int credential_properties;
};

/*
 * How a request ended (struct browser_authenticator_result's status), the
 * DOMException the page gets for each but the first.
 */
enum browser_authenticator_status {
	BROWSER_AUTHENTICATOR_OK,
	/* NotAllowedError: the user declined, the time ran out, no credential matched, or there was no authenticator. */
	BROWSER_AUTHENTICATOR_NOT_ALLOWED,
	/* InvalidStateError: create: an authenticator holds a credential of excludeCredentials. */
	BROWSER_AUTHENTICATOR_INVALID_STATE,
	/* NotSupportedError: no authenticator does what was asked (no algorithm of the page's list, no user verification). */
	BROWSER_AUTHENTICATOR_NOT_SUPPORTED,
	/* ConstraintError: a requirement (a resident key, user verification) no authenticator meets. */
	BROWSER_AUTHENTICATOR_CONSTRAINT,
	/* UnknownError: anything else. */
	BROWSER_AUTHENTICATOR_UNKNOWN
};

/* The form of a successful answer. */
enum browser_authenticator_form {
	/* CTAP2: the authenticator data, the signature and the rest as the authenticator gave them. */
	BROWSER_AUTHENTICATOR_FORM_CTAP2,
	/* CTAP1 (U2F): the engine builds the authenticator data from the U2F response (the u2f_* members). */
	BROWSER_AUTHENTICATOR_FORM_U2F
};

/*
 * An answer to a request.  Every pointer is valid during the call only
 * (the engine copies what it keeps).  On a status other than OK only
 * status counts.  The members a form and an operation use:
 *
 * - get, CTAP2: credential_id (the credential used; for a request with one
 *   allowed credential the engine takes that one when it is NULL),
 *   authenticator_data, signature (as CTAP2 gives them), user_handle
 *   (NULL: none).
 * - get, U2F: credential_id, u2f_presence (bit 0: user present),
 *   u2f_counter, u2f_signature (DER).  The engine makes the authenticator
 *   data: SHA-256 of rp_id (or of the request's appid when appid_used is
 *   set), the flags, the counter.
 * - create, CTAP2: credential_id (NULL: the engine reads it from the
 *   authenticator data), authenticator_data, attestation_format (the
 *   fmt's text, "none" for none), attestation_statement (the attStmt as
 *   CBOR; NULL for none), transports.
 * - create, U2F: u2f_public_key (65 bytes), credential_id (the key
 *   handle), u2f_certificate (X.509 DER), u2f_signature (DER).  The engine
 *   makes the "fido-u2f" attestation.
 * - attachment: the authenticator's (platform or cross-platform), for
 *   PublicKeyCredential.authenticatorAttachment (ANY: not known).
 * - appid_used: get: the credential was found with the appid, not the
 *   relying party's ID.
 * - resident_key: create: whether the credential is resident (credProps:
 *   BROWSER_AUTHENTICATOR_OPTION_UNSET when not known).
 */
struct browser_authenticator_result {
	enum browser_authenticator_status status;
	enum browser_authenticator_form form;
	const unsigned char *credential_id;
	size_t credential_id_length;
	const unsigned char *authenticator_data;
	size_t authenticator_data_length;
	const unsigned char *signature;
	size_t signature_length;
	const unsigned char *user_handle;
	size_t user_handle_length;
	const char *attestation_format;
	const unsigned char *attestation_statement;
	size_t attestation_statement_length;
	unsigned transports;
	enum browser_authenticator_attachment attachment;
	int appid_used;
	int resident_key;
	uint8_t u2f_presence;
	uint32_t u2f_counter;
	const unsigned char *u2f_signature;
	size_t u2f_signature_length;
	const unsigned char *u2f_public_key;
	const unsigned char *u2f_certificate;
	size_t u2f_certificate_length;
};

/*
 * A page's request for a new top-level window (the open_window callback): a
 * link or a form whose target is _blank or names no window the page may
 * navigate, or window.open of such a name (a script's window.open of a
 * top-level page asks with or without an opener; window_number says that
 * the page keeps the window).  All of it is valid during the call only.
 *
 * - url: the location to open, absolute.
 * - name, referrer, opener_origin: NULL is the same as "".
 * - name: the new window's name (window.name, which its documents keep); ""
 *   when the target was _blank.
 * - referrer: the Referer the first request carries, made from the location
 *   of the document that asked under the referrer policy the request was
 *   made with ("" for none: rel="noreferrer", the no-referrer policy, or a
 *   document that is not a web page).
 * - opener_origin: the origin of the document that asked, as the engine
 *   serializes one (a tuple's text, "file://", or "null" for an opaque
 *   one).
 * - method: "GET" or "POST" (NULL is "GET").  For a POST, body (of
 *   body_length bytes) and content_type are the form's submission, which
 *   the first request carries.
 * - sandbox: the sandboxing flags the new window's documents are born in
 *   (0 for none): the asking document's when it is sandboxed and its
 *   sandbox does not allow popups to escape it.  The engine does not
 *   interpret it for the program: the view's options take it back as it is
 *   (sandbox), and the program neither keeps nor reads its bits.
 * - noopener: nonzero when the new window gets no opener (rel="noopener" or
 *   "noreferrer", a _blank link or form, a noopener feature of
 *   window.open).  Where window_number is not 0 the new window's pages
 *   have the asking page as their window.opener, and the asking page reaches
 *   them; a request that is not noopener asks the program to give the new view a
 *   copy of the asking view's sessionStorage of opener_origin (the options'
 *   session_source and session_origin), as a window with an opener is born
 *   with one.
 * - popup: nonzero when window.open's features ask for a popup window, as
 *   HTML's check for one reads them (noopener and noreferrer, taken out
 *   first, ask for none); 0 for a link or a form.  A program that shows more
 *   than one page in a window shows such a window in one of its own.
 * - width, height: the size of the page the features ask for (width or
 *   innerWidth, height or innerHeight), in CSS pixels; 0 where they ask for
 *   none.  They are the page's own words, up to 1000000: the program keeps
 *   the window within the screen.
 * - background: nonzero when the person asked for a link in a tab behind the
 *   page (Control with the click, or the middle button): the program keeps
 *   the page that asked in front.  (BROWSER_API_VERSION 21: the request
 *   gained background.)
 * - window_number: the number by which the page reaches the new window (0:
 *   it does not).  The program does not read it: it gives it to the view it
 *   makes (struct browser_view_options's window_number), or gives it back
 *   with browser_open_drop.  It is the program's when open_window returned
 *   0, and stays the engine's when it returned an error.
 *   (BROWSER_API_VERSION 28: the request gained window_number.)
 * (BROWSER_API_VERSION 12: the request gained popup, width and height.)
 */
struct browser_open_request {
	const char *url;
	const char *name;
	const char *referrer;
	const char *opener_origin;
	const char *method;
	const unsigned char *body;
	size_t body_length;
	const char *content_type;
	unsigned sandbox;
	int noopener;
	int popup;
	unsigned width;
	unsigned height;
	int background;
	uint64_t window_number;
};

/* What the clipboard callback is asked (struct browser_clipboard_request's operation). */
enum browser_clipboard_operation {
	/* Put the request's items on the system's clipboard, in place of what is there, and answer whether it is done. */
	BROWSER_CLIPBOARD_WRITE,
	/* Read the clipboard for a paste the person made, and answer with what it holds. */
	BROWSER_CLIPBOARD_READ,
	/* The read of that number is over without its answer (it took too long, or the page went away); this is not answered. */
	BROWSER_CLIPBOARD_CANCEL,
	/*
	 * A script of the page asks to read the clipboard, and the person has not said whether it may: ask the person (naming the
	 * page's host, browser_view_url), and when they allow it answer as a READ.  EACCES: the person refused; ECANCELED: the
	 * question went away without an answer; 0, ENOENT, EFBIG and ETIMEDOUT: the person allowed it, and this is what the read
	 * gave; anything else: it was not asked.
	 */
	BROWSER_CLIPBOARD_ASK_READ
	/* A later library may ask more under the same BROWSER_API_VERSION: a program returns ENOTSUP for one it does not know. */
};

/* A form of what the clipboard holds: its MIME type (text/plain is UTF-8, without a NUL at its end) and its bytes. */
struct browser_clipboard_item {
	const char *type;
	const void *data;
	size_t length;
};

/*
 * What a view asks of the program's clipboard.  Every pointer is valid
 * during the call only.
 *
 * - id: the request's number, which its answer names (never 0).  It is the
 *   view's own: another view may use the same.  A view has one read of the
 *   person's and one of its scripts' out at a time.
 * - items, item_count: what to write, the richest form first (a program
 *   writes the types it can, and answers ENOTSUP when it can none); for a
 *   read (READ or ASK_READ), the types the engine takes, the one it likes
 *   most first, with data NULL and length 0 (the program reads no other).
 * - limit: the longest an item of the answer may be, in bytes; a longer one
 *   is answered with EFBIG, and never cut (0 but for a read).
 *
 * BROWSER_CLIPBOARD_READ comes for a paste the person asked for (the keys,
 * or the program's menu), and for a script of a page the person allowed
 * (the answer to an ASK_READ); BROWSER_CLIPBOARD_WRITE for the person's
 * copy and cut, and for a script within the person's activation.  The
 * program must not wait for the clipboard's owner in the callback: it
 * answers when it knows, from inside the callback or later.  The engine
 * waits two seconds for either's answer (an ASK_READ's, until the person
 * answers, and a CANCEL ends it when the page goes), and holds the person's
 * further input for no longer: a read is then cancelled, and a write taken
 * as failed without a word (what was being cut stays in its field, and an
 * answer that comes later is dropped).
 * The program keeps what is copied and pasted, and how long it is, out of
 * its logs.
 */
struct browser_clipboard_request {
	uint64_t id;
	enum browser_clipboard_operation operation;
	const struct browser_clipboard_item *items;
	size_t item_count;
	size_t limit;
};

/* What the choose_file callback is asked (struct browser_file_request's operation). */
enum browser_file_operation {
	/* Let the person choose a file to give the page (more than one when multiple is set and the program can). */
	BROWSER_FILE_OPEN,
	/* Let the person choose a folder, whose files are given: the answer is the folder's path. */
	BROWSER_FILE_FOLDER,
	/* The request of that number is over without its answer (the page went away); this is not answered. */
	BROWSER_FILE_CANCEL
};

/*
 * A page's request for the person's files (an <input type=file> was
 * pressed).  Every pointer is valid during the call only.
 *
 * - id: the request's number, which its answer names (never 0).  A view has
 *   one request out at a time.
 * - multiple: nonzero when the page takes more than one file.
 * - extensions: the file name extensions the page would like, in lower case
 *   without their dots, separated by spaces ("png jpg"); NULL for any file.
 *   It is a hint: the person may choose any other file.
 */
struct browser_file_request {
	uint64_t id;
	enum browser_file_operation operation;
	int multiple;
	const char *extensions;
};

/*
 * A drag the page begins (drag_start): the data as other programs are given
 * it (count may be 0: a drag that only this page understands still goes on,
 * so the program gives it some type of its own), the operations the source
 * allows (BROWSER_DRAG_* together; 0: it is dropped nowhere), and what to
 * show under the pointer, with the point of it the pointer is at (NULL: the
 * page has none).  Every pointer is valid during the call only.  A picture
 * whose url is not NULL is the image the page drags itself: the program offers
 * it as "image/png" too, and its URL as the text when the items have none.
 */
struct browser_drag {
	const struct browser_clipboard_item *items;
	size_t count;
	unsigned actions;
	const struct browser_image *picture;
	int hot_x;
	int hot_y;
};

/* Compares the characters as they were typed (browser_view_find): without it, letters of either case, of either width, hiragana and katakana, and letters with and without accents are the same. */
#define BROWSER_FIND_MATCH_CASE		0x01U

/*
 * What a search in the page has found: how many places, which of them is the
 * one marked (from 1; 0: none), whether the whole page was looked at, and
 * whether there are more places, or more text, than a search takes.
 */
struct browser_find {
	unsigned count;
	unsigned current;
	int done;
	int capped;
};

/*
 * The program's callbacks (any may be NULL) and the pointer they get back.
 *
 * A callback must not destroy the view (browser_view_destroy): the view is
 * in the middle of the call that reached it, and a page's script may be
 * running.  The program destroys it after that call has returned.  On a
 * view driven from the caller's thread, a callback may call
 * browser_view_load, _stop and _go.
 *
 * - redraw: the content or the scroll changed; draw it again.
 * - title: the document's title changed (after a script set it).
 * - committed: a page became the one shown (a navigation, the history or
 *   a reload); browser_view_url, _title and _can_go tell its state.
 * - load: a load of an http or https page started (it is fetched without
 *   blocking), was stopped, or failed (error is an errno value, reason a
 *   text for what else is known of why, or "").  url is the location loaded.
 * - link: a click or Enter opens a link (href as the document has it);
 *   the program allows the view to follow it, or denies it (and may open
 *   it some other way).
 * - console: a script wrote to the console (level 0 log, 1 info, 2 warn, 3 error).
 * - script_error: a timer's script failed (error is an errno value).
 * - image: the answer to browser_view_request_image: 0 with the image
 *   (valid during the call: a program that keeps it copies the record and
 *   sets its pixels and url to NULL, and frees the copy's with
 *   browser_view_image_release), or an errno value (ENOENT when no image
 *   was there) with NULL.
 * - field: the answer to browser_view_focus_field in a view of its own
 *   threads: 0 with the caret's rectangle of the field that took the focus
 *   (x, y, width, height in the view's pixels), or an errno value (ENOENT
 *   when there was none) with NULL.
 * - authenticate: a page asks for an authenticator (WebAuthn; see struct
 *   browser_authenticator_request): the program answers with
 *   browser_view_authenticator_answer, from inside the callback or later,
 *   from the thread that calls the view; a request with the operation
 *   CANCEL ends one it has not answered.  NULL: the page sees no WebAuthn.
 * - open_window: a page asks for a new top-level window (see
 *   struct browser_open_request); the program makes a view in a window of
 *   its own (struct browser_view_options's window_name, sandbox and
 *   session_source say what the new view takes from the request), loads the
 *   request in it with browser_view_open, and returns 0, or an errno value
 *   when it cannot (the page is not told).  The engine asks only within a
 *   page's user activation, and one activation asks for one window: a
 *   request the page makes without one is refused and never gets here.
 *   window.open of a top-level page asks with or without an opener (the
 *   request's window_number says that the page keeps the window).  NULL:
 *   the program has no other window, and a request
 *   opens in place of the page's top-level document, as the page's own
 *   navigation of its top would (the same sandbox and framebusting checks
 *   apply).
 * - fullscreen: a page asks to make the program's window fullscreen (on 1)
 *   or to leave it (on 0); the program makes its window so and tells the
 *   view with browser_view_set_fullscreen, from inside the callback or
 *   later, and returns 0, or an errno value when it cannot (the page's
 *   request then fails).  The engine asks only within a page's user
 *   activation.  NULL: the program cannot, and the page sees no full screen.
 * - clipboard: the person or a page writes the clipboard, the person
 *   pastes, or a page asks to read it (see struct
 *   browser_clipboard_request); the program returns 0
 *   and answers the request (browser_view_clipboard_answer), or returns an
 *   errno value, which is the answer unless it gave one already.  NULL:
 *   nothing is copied or cut, and a paste finds nothing.
 * - focus_left: Tab (or, backward 1, Shift+Tab) went past the last (first)
 *   element of the page: nothing in the page has the focus.  The program may
 *   give the keyboard to a control of its own, and tells the view with
 *   browser_view_focus.  NULL: the next Tab starts from that end of the
 *   page.  (BROWSER_API_VERSION 13: the callbacks gained focus_left.)
 * - drag_text: the person moved the pointer from a press of the mouse's main
 *   button inside the page's selection: the program may drag the selected
 *   text out, while the button is held.  items are its forms (text/plain
 *   always, text/html when it has one), as a copy would give them, valid
 *   during the call only.  The selection stays, and the page does no more
 *   with that press: a program that starts a drag lets go of the button it
 *   holds, and one that does not loses nothing.  NULL: a move from a press
 *   inside the selection begins a new selection.  (BROWSER_API_VERSION 14:
 *   the callbacks gained drag_text.)  A program that does not start a drag
 *   of them calls browser_view_drag_end(view, BROWSER_DRAG_NONE).
 * - drag_answer: what a drop of the drag over the page would do where the
 *   pointer is (a BROWSER_DRAG_*), after browser_view_drag_over; in a view
 *   of its own threads, only when it changed.  (BROWSER_API_VERSION 15: the
 *   callbacks gained drag_answer.)
 * - choose_file: a page asks for the person's files (see struct
 *   browser_file_request): the program answers with
 *   browser_view_files_answer, from inside the callback or later.  NULL:
 *   pressing a file input does nothing.  (BROWSER_API_VERSION 18: the
 *   callbacks gained choose_file.)
 * - context_menu: after a press of the secondary button, or a tap with it,
 *   whose contextmenu event the page did not cancel.  x and y are the place
 *   of the press in the view, and edits is the sum of the BROWSER_EDIT_* that
 *   can be carried out now.  The program may show a menu, and gives what the
 *   person chooses to the page as Control with C, X, V or A
 *   (browser_view_key).  A menu that takes the pointer, so that the button's
 *   release never comes, calls browser_view_cancel_press.  NULL: nothing is
 *   shown.  (BROWSER_API_VERSION 16: the callbacks gained context_menu.)
 *   link is the absolute URL of the link the press landed on, valid during
 *   the call only, or NULL for none, or for one the view cannot tell (a
 *   frame's).  (BROWSER_API_VERSION 23: context_menu gained link.)
 * - drag_start: the pointer drags a draggable element or the selected text
 *   of the page out, with the main button held.  The program starts its
 *   drag and reports 0, or an errno value when it starts none (the page is
 *   then told that the drag is over).  From then on the drag has the
 *   pointer: the program gives back what comes over the view, and its end,
 *   with browser_view_drag_*.  In place of drag_text when both are given;
 *   NULL: elements are not dragged.  (BROWSER_API_VERSION 19: the callbacks
 *   gained drag_start.)
 * - resubmit: the program's reload (browser_view_go by 0) of a page a form's
 *   POST brought would send the POST again: the program asks the person and
 *   answers with browser_view_resubmit_answer, from inside the callback or
 *   later, and returns 0, or an errno value when it cannot ask (nothing is
 *   then sent, and the console says why).  Nothing is sent, and the page
 *   hears nothing, until the answer; a second reload asks nothing more.  id
 *   numbers the question; a call with id 0 says the question asked before no
 *   longer holds (the page or its step of the history went), except at the
 *   view's end.  NULL: the program's reload sends no POST again.
 *   (BROWSER_API_VERSION 20: the callbacks gained resubmit.)
 * - zoom: the person asks for the page larger (step 1), smaller (-1) or at
 *   its own size (0), with Control and the plus, the minus or the zero, or
 *   Control with the wheel over it, and neither the page's scripts nor a
 *   PDF's viewer took it.  The program lays the view out at another scale
 *   (browser_view_resize_scaled).  NULL: the keys do nothing, and the wheel
 *   scrolls the page.  (BROWSER_API_VERSION 22: the callbacks gained zoom.)
 * - library_ask: the person asks for the program's history or bookmarks with
 *   a key (what is a BROWSER_LIBRARY_ value), and the page's scripts did not
 *   take the key.  NULL: the keys do nothing.  (BROWSER_API_VERSION 25: the
 *   callbacks gained library_ask.)
 * - find_told: what the search browser_view_find asked for has found so
 *   far: once it is done, now and then while it goes on, and again when the
 *   page changed or another page came and that is not what was told last.
 *   (BROWSER_API_VERSION 26: the callbacks gained find_told.)
 * - find_ask: the person asks to look for words in the page with Control
 *   and F (step 0), or for the next place (step 1: F3, Control and G) or
 *   the one before (step -1: those with Shift), and the page did not take
 *   the key.  The program shows a field for the words and calls
 *   browser_view_find and browser_view_find_next.  NULL: the keys do
 *   nothing.  (BROWSER_API_VERSION 26: the callbacks gained find_ask.)
 * - close_window: the page asks that its window be closed.  The program must
 *   not destroy the view inside the callback: it closes the window (or the
 *   tab) afterwards.  NULL: a page closes no window.
 *   (BROWSER_API_VERSION 28: the callbacks gained close_window.)
 *
 * In a view of its own threads (BROWSER_THREADING_OWN) every callback but
 * link is called on the program's thread, from browser_view_process; link
 * is called on the view's script thread, since the view needs its answer at
 * once: it must not call into the view nor touch the program's window.
 */
struct browser_callbacks {
	void (*redraw)(void *context, struct browser_view *view);
	void (*title)(void *context, struct browser_view *view, const char *title);
	void (*committed)(void *context, struct browser_view *view);
	void (*load)(void *context, struct browser_view *view, enum browser_load_state state, const char *url, int error,
	    const char *reason);
	enum browser_policy (*link)(void *context, struct browser_view *view, const char *href);
	void (*console)(void *context, struct browser_view *view, int level, const char *text, size_t length);
	void (*script_error)(void *context, struct browser_view *view, int error);
	void *context;
	void (*image)(void *context, struct browser_view *view, int error, struct browser_image *image);
	void (*field)(void *context, struct browser_view *view, int error, const float *caret);
	void (*authenticate)(void *context, struct browser_view *view, const struct browser_authenticator_request *request);
	int (*open_window)(void *context, struct browser_view *view, const struct browser_open_request *request);
	int (*fullscreen)(void *context, struct browser_view *view, int on);
	int (*clipboard)(void *context, struct browser_view *view, const struct browser_clipboard_request *request);
	void (*focus_left)(void *context, struct browser_view *view, int backward);
	void (*drag_text)(void *context, struct browser_view *view, const struct browser_clipboard_item *items, size_t count);
	void (*drag_answer)(void *context, struct browser_view *view, unsigned action);
	void (*choose_file)(void *context, struct browser_view *view, const struct browser_file_request *request);
	void (*context_menu)(void *context, struct browser_view *view, float x, float y, unsigned edits, const char *link);
	int (*drag_start)(void *context, struct browser_view *view, const struct browser_drag *drag);
	int (*resubmit)(void *context, struct browser_view *view, uint64_t id);
	void (*zoom)(void *context, struct browser_view *view, int step);
	void (*library_ask)(void *context, struct browser_view *view, int what);
	void (*find_told)(void *context, struct browser_view *view, const struct browser_find *found);
	void (*find_ask)(void *context, struct browser_view *view, int step);
	void (*close_window)(void *context, struct browser_view *view);
};

/*
 * The program's GPU a view draws with: its instance, its device and a
 * queue family of the device that draws (the view submits on queue 0 of it
 * when it draws by itself).  Whichever way it draws, it also submits on that
 * queue, from the thread that draws, and waits for it, to make the images it
 * made for the frame usable: the program uses queue 0 from no other thread
 * meanwhile.
 *
 * flags says what else the device was made with.  BROWSER_GPU_SHARED_IMAGES:
 * it has the extensions that read images made on another device
 * (VK_KHR_external_memory and VK_KHR_external_memory_fd, on an instance made
 * with VK_KHR_get_physical_device_properties2 and
 * VK_KHR_external_memory_capabilities).  Without it the view draws such an
 * image as nothing.  (BROWSER_API_VERSION 27: the GPU gained flags.)
 */
struct browser_gpu {
	VkInstance instance;
	VkPhysicalDevice physical;
	VkDevice device;
	uint32_t queue_family;
	uint32_t flags;
};

/* The device reads images made on another device (struct browser_gpu's flags). */
#define BROWSER_GPU_SHARED_IMAGES	0x1U

/*
 * An image of the program's the view draws into: the image, a 2D view of
 * it as a color attachment, its format (8-bit UNORM; the renderer blends
 * the stored values), the layout the drawing leaves it in, and its size in
 * pixels.  The view clears the whole image first, so whatever layout it
 * was in will do.  usage is the usage flags the image was made with: a
 * backdrop-filter is drawn on the GPU when the image can be copied out of
 * (VK_IMAGE_USAGE_TRANSFER_SRC_BIT), and by the CPU when it cannot.
 * (BROWSER_API_VERSION 8: the target gained usage.)
 *
 * width and height are the whole image's.  The page is drawn below its top
 * offset_y rows, in the height - offset_y rows left (the size the program
 * gives the view), and those offset_y rows are only cleared with the page's
 * background, for the program to paint over.  0 draws the page over the
 * whole image; offset_y must be less than height (EINVAL).  The places the
 * view tells of (the caret, a video's hole, a picture's place) and those it
 * is given (the pointer) stay the page's, from its top left: the program
 * adds or takes away offset_y.  (BROWSER_API_VERSION 12: the target gained
 * offset_y.)
 */
struct browser_target {
	VkImage image;
	VkImageView view;
	VkFormat format;
	VkImageLayout new_layout;
	uint32_t width;
	uint32_t height;
	VkImageUsageFlags usage;
	uint32_t offset_y;
};

/* Why a Vulkan call of the engine failed: the call (or the step) and what it returned. */
struct browser_gpu_failure {
	const char *operation;
	VkResult result;
};

/*
 * What a view is made with: the interface's version (BROWSER_API_VERSION),
 * the fonts (NULL, or NULL fields, for the defaults), the callbacks, the
 * outermost stack frame of the thread that uses it (the heaps of its pages
 * scan the stack up to it; the program's calls into the view are made from
 * frames inside it), its size in pixels, how it fetches (zero is
 * BROWSER_FETCH_DEFAULT), the GPU it draws with (NULL for none yet;
 * browser_view_set_gpu gives it one later), the program's wake with
 * the context it is called with (NULL for none: a program without a
 * window settles the view instead), and the instance it belongs to (NULL
 * for the process's default instance; it must outlive the view).
 *
 * threading says where the view's pages run.  BROWSER_THREADING_CALLER
 * (zero): on the thread that calls the view, which waits in each call for
 * the pages' scripts, layout and network (a program without a window, the
 * tests and tools).  BROWSER_THREADING_OWN: on threads of the view's own (a
 * window's program): the program's thread only hands the view its inputs
 * and commands, which are queued in the order they come and return at once
 * (0, ENOMEM, or ENOBUFS when 1024 presses wait already: the program drops
 * the press), and reads the state the view published last (the location,
 * the title, the history, the load's progress, the scroll, the document's
 * height and range, the text input's), which browser_view_process brings
 * up to date before it calls the callbacks; the strings stay valid until
 * the next browser_view_process.  The view's stack_base is not used then.
 * frame_wake (with frame_wake_context; NULL for none) tells the drawing
 * thread there is something new to draw: it is called from the view's
 * thread when the page committed a new frame, and from the program's thread
 * in browser_view_scroll_to and _set_overscroll once a frame is committed
 * (never before the first), the drawing thread then drawing the latest
 * committed frame at the scroll the program placed.  It is called with none
 * of the view's locks held; it must not call into the view, nor wait for the
 * program's or the drawing thread.  The program's drawing thread draws the latest committed
 * frame (browser_view_render, _render_pixels), owns the view's GPU side
 * (browser_view_set_gpu, _release_targets) and tells of each present
 * (browser_view_presented), when the page's animation frames run and its
 * next frame is committed.  In a view of its own threads
 * browser_view_settle, _dump and _draw_pixels are the program's calls
 * that wait for the view's thread (below), _prepare, _draw, _record and
 * _image_at report ENOTSUP, and browser_view_timeout reports -1.
 *
 * A view opened for a page's request (the open_window callback) is made
 * with the request's window_name (the window's name, which its documents
 * keep as a window keeps its name; NULL or "" for none) and sandbox (the
 * sandboxing flags its documents are born in, as the request gave them; 0
 * for none).
 * session_source, a view of the same instance made on the same thread as
 * this one (NULL for none), gives it a copy of its sessionStorage as it is
 * now: that of the origin session_origin names (as struct
 * browser_open_request's opener_origin gives one), or all of it when
 * session_origin is NULL; the two views do not share it afterwards.
 * (BROWSER_API_VERSION 7: the options gained window_name, sandbox,
 * session_source and session_origin, and the callbacks open_window.)
 * window_number is the request's (0 for none).  The view has it when
 * browser_view_create returned 0; it is still the program's after an error.
 * (BROWSER_API_VERSION 28: the options gained window_number, and
 * browser_open_drop was added.)
 */
struct browser_view_options {
	int version;
	const struct browser_fonts *fonts;
	const struct browser_callbacks *callbacks;
	const void *stack_base;
	unsigned width;
	unsigned height;
	enum browser_fetch fetch;
	const struct browser_gpu *gpu;
	browser_wake wake;
	void *wake_context;
	struct browser_instance *instance;
	int threading;
	browser_wake frame_wake;
	void *frame_wake_context;
	const char *window_name;
	unsigned sandbox;
	const struct browser_view *session_source;
	const char *session_origin;
	uint64_t window_number;
};

/* Where a view's pages run (struct browser_view_options's threading). */
#define BROWSER_THREADING_CALLER	0
#define BROWSER_THREADING_OWN		1

/*
 * The number of the state a view published last (the getters' state): it
 * grows with each new state, 0 before the first and in a view of the
 * caller's thread.
 */
uint64_t browser_view_snapshot_serial(const struct browser_view *view);

/*
 * The drawing thread's side of a view of its own threads.  The page
 * commits a frame (its display list, the scroll and the size it was laid
 * out at) after a round that changed it, when the drawing thread
 * presented the frame committed before (or a short while passed without a
 * present, or it never tells of presents); a new size, a new document, a
 * settle and browser_view_draw_pixels commit at once.  Nothing changes a
 * committed frame, so the drawing thread draws the latest while the page
 * goes on (a long script, a layout), at any size (what the frame leaves is its
 * canvas color).  Until the view's thread runs the scroll and the shift
 * past an end the program placed last (browser_view_scroll_to,
 * _set_overscroll), the drawing draws the latest committed frame at them,
 * kept inside the frame's document as the view keeps them, the boxes that
 * stay with the viewport (fixed and sticky ones) moved as the view would
 * move them; a frame whose page has boxes the drawing cannot move so (a
 * sticky box inside another moving box, a box an anchor in a sticky box
 * places, a positioned box that is not a block inside a moving one) or
 * shows a view transition is drawn at its own scroll.
 * browser_view_drawn_scroll_y reports the scroll of the drawing made last.
 *
 * browser_view_render_pixels draws the latest committed frame with the
 * CPU into the caller's pixels (0xAARRGGBB, width by height, rows stride
 * bytes apart), or does as browser_view_draw_pixels in a view of the
 * caller's.  browser_view_render records the drawing of it into the
 * caller's image on the view's GPU (browser_view_set_gpu), render pass and
 * all, into a command buffer the caller began and submits, and gives the
 * frame's number; the drawing recorded before must have finished.  In a
 * view of the caller's thread it does as browser_view_record (number 0).
 * Both report 0, ENOENT when no frame is committed yet, EINVAL, and the
 * GPU's errors as browser_view_record does.  Drawing calls of several
 * threads take turns.  browser_view_presented tells the view the frame of
 * a number was presented: the page's animation frames
 * (requestAnimationFrame) wait for it, so that they stop while the window
 * is not presented; nothing in a view of the caller's thread.  A number
 * of 0 is the frame the view drew last for the drawing thread
 * (browser_view_render, _render_pixels).  It reaches the frames of the
 * view's page that run on threads of their own, so it must not run
 * alongside browser_view_destroy: the drawing thread stops first.
 */
int browser_view_render_pixels(struct browser_view *view, uint32_t *pixels, unsigned width, unsigned height, size_t stride);
int browser_view_render(struct browser_view *view, const struct browser_target *target, VkCommandBuffer commands, uint64_t *serial);
void browser_view_presented(struct browser_view *view, uint64_t serial);

/*
 * A video shown under the window (a view of its own threads).
 *
 * Where the program can show a decoded picture on a layer below its
 * window, the view leaves a hole (a see-through rectangle of premultiplied
 * alpha 0) in the frame it draws where the video is, and hands the program
 * the picture and where the hole is; the program shows the picture under
 * the window.  The video is shown this way only while the program tells
 * what it can show (browser_view_set_video_caps) and lets holes be drawn
 * (browser_view_video_allow), and only for a video the page lays out
 * where a hole is possible (not in a filter, under a backdrop filter, in
 * an iframe, with controls, or smaller than 160 by 90 pixels); at most one
 * video of a view is shown this way at a time.  Otherwise the video is
 * drawn into the frame as before, and a video that stops fitting is drawn
 * so again from its next key frame.  The view's options and
 * BROWSER_API_VERSION are unchanged (calls added).
 *
 * browser_view_set_video_caps tells what the program can show (from any
 * thread; NULL for nothing: a video shown this way goes back into the
 * frame).  formats is BROWSER_VIDEO_NV12 or 0, flags BROWSER_VIDEO_BELOW
 * (a layer below the window's frame), and the largest picture and the
 * largest place, in pixels.  Caps with formats 0 keep a layer already
 * shown and start no new one.
 *
 * browser_view_set_video_wake gives the call the view makes, from its own
 * thread, when a picture came or a layer ended, so that the drawing
 * thread calls browser_view_video_next; it must not call into the view and
 * may be called when nothing changed.  browser_view_video_allow says that
 * the drawing thread is ready to have holes drawn (0 until the program
 * says so; the frame must be one whose alpha the program composes as
 * premultiplied); from the drawing thread.
 *
 * browser_view_video_layers, called by the drawing thread after each
 * browser_view_render or _render_pixels, tells what the frame drew: one
 * entry per hole, shown 1, its place in pixels from the page's top left
 * (x, y, width, height) and the part of the picture it shows as shares of the picture's
 * size (src_x and src_y from the top left, src_width and src_height, each
 * 0 to 1), and one entry with shown 0 for each layer that was shown by
 * the frame before and has no hole now.  picture is a picture the caller
 * has a reference to and must browser_video_picture_release (or pass on
 * to its video), or NULL when the one shown stays; a layer that is shown
 * again after it was hidden gets the one it showed last.  *count is the
 * number of entries; at most capacity are written (the others are told
 * by the next call).  Reports 0, or EINVAL.
 *
 * browser_view_video_next, called by the drawing thread when the wake came
 * (or after a frame), reports 1 with *layer when the shown layer has a new
 * picture (its place the frame's, shown 1, picture a reference), 2 when a
 * layer has a picture but no hole in the frame drawn last (the drawing
 * thread draws the frame again; told once for each new frame and each
 * change of browser_view_video_allow, so that a video that cannot have a
 * hole is not asked for again and again), and 0 when nothing is new.
 *
 * A picture is counted and holds only the decoded picture of the video
 * (its decoder keeps it from decoding again over it until the last
 * reference is released): browser_video_picture_scanout describes it
 * (a descriptor of its image and the description the system gave for it,
 * which stay valid while the picture does), _retain adds a reference
 * and _release ends one, from any thread.
 */
#define BROWSER_VIDEO_NV12	1U
#define BROWSER_VIDEO_BELOW	1U

struct browser_video_caps {
	unsigned formats;
	unsigned flags;
	uint32_t max_src_width;
	uint32_t max_src_height;
	uint32_t max_dst_width;
	uint32_t max_dst_height;
};

struct browser_video_picture;

struct browser_video_scanout {
	int fd;
	const void *description;
	size_t description_size;
	uint32_t image_width;
	uint32_t image_height;
	uint32_t x;
	uint32_t y;
	uint32_t width;
	uint32_t height;
	unsigned colour;
	int full_range;
	uint64_t identity;
	uint32_t slot;
};

struct browser_video_layer {
	uint32_t id;
	int shown;
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;
	double src_x;
	double src_y;
	double src_width;
	double src_height;
	struct browser_video_picture *picture;
};

void browser_view_set_video_caps(struct browser_view *view, const struct browser_video_caps *caps);
void browser_view_set_video_wake(struct browser_view *view, browser_wake wake, void *context);
void browser_view_video_allow(struct browser_view *view, int allow);
int browser_view_video_layers(struct browser_view *view, struct browser_video_layer *layers, size_t capacity, size_t *count);
int browser_view_video_next(struct browser_view *view, struct browser_video_layer *layer);
int browser_video_picture_scanout(const struct browser_video_picture *picture, struct browser_video_scanout *scanout);
void browser_video_picture_retain(struct browser_video_picture *picture);
void browser_video_picture_release(struct browser_video_picture *picture);

/*
 * The diagnostic counters of a view and of the engine it runs on, for
 * measuring (a diagnostic interface: nothing in the engine depends on
 * them).  A program sets stats->version to BROWSER_STATS_VERSION and
 * calls browser_view_stats, from any thread, at any time: it does not
 * wait for the view's threads (it reads counters they keep up to date),
 * so it answers during a long script too.
 *
 * Each item is a name and a signed value.  The names are the library's
 * static strings (lowercase words joined by dots, such as "mem.js" or
 * "mark.load"), valid as long as the library is loaded; the unit is in
 * the name's last word (".bytes", ".us" for microseconds, ".count") or
 * documented with the name.  An item the engine cannot tell (a mark not
 * reached yet, a count the system has no way to read) is left out rather
 * than given as zero.  Items of the engine (names starting "mem.", "js.",
 * "net.", "gpu.", "font.", "image.", "style.", "layout.", "list.",
 * "intern.", "mse.", "media.", and "video.present.late.count") count for the whole process, every view included; the
 * others are the view's.  The items fit in BROWSER_STATS_MAX; scripts
 * lists the scripts whose first run took longest, longest first.
 *
 * Reports 0; EINVAL when view or stats is NULL; ENOTSUP when
 * stats->version is not BROWSER_STATS_VERSION (stats is left as it was).
 * The view's options and BROWSER_API_VERSION are unchanged (a call
 * added).
 */
#define BROWSER_STATS_VERSION		2
#define BROWSER_STATS_MAX		320
#define BROWSER_STATS_SCRIPTS		8
#define BROWSER_STATS_URL		160

struct browser_stat {
	const char *name;
	int64_t value;
};

struct browser_stat_script {
	char url[BROWSER_STATS_URL];
	int64_t microseconds;
};

struct browser_stats {
	int version;
	unsigned count;
	struct browser_stat items[BROWSER_STATS_MAX];
	unsigned script_count;
	struct browser_stat_script scripts[BROWSER_STATS_SCRIPTS];
};

int browser_view_stats(const struct browser_view *view, struct browser_stats *stats);

/*
 * Asks for the image at a place of the view (a picture dragged out): the
 * answer is the image callback (in a view of the caller's thread, before
 * this returns).  Reports 0, or ENOMEM.
 */
int browser_view_request_image(struct browser_view *view, float x, float y);

/*
 * Answers a request of the authenticate callback: id is the request's
 * number.  The answer is copied; a page that no longer waits (the request
 * was cancelled, the page went away) drops it.  In a view of its own
 * threads the answer is queued and returns at once.  Reports 0, ENOENT
 * for a number the view does not wait for, or ENOMEM.  The view's options
 * are unchanged but for the callbacks' new member (BROWSER_API_VERSION 6).
 */
int browser_view_authenticator_answer(struct browser_view *view, uint64_t id, const struct browser_authenticator_result *result);

/*
 * Answers a request of the choose_file callback: id is the request's
 * number, paths the count absolute paths chosen (the folder's alone for a
 * BROWSER_FILE_FOLDER), copied; count 0 says that the person cancelled.  The
 * page reads the files, and learns no more of a path than the file's name.
 * In a view of its own threads the answer is queued and returns at once.
 * Reports 0, ENOENT for a number the view does not wait for, EINVAL (count
 * is not 0 and a path is NULL or not absolute), or ENOMEM.
 */
int browser_view_files_answer(struct browser_view *view, uint64_t id, const char *const *paths, size_t count);

/*
 * Answers a request of the clipboard callback, on the program's thread: id
 * is the request's number, and error 0 or why it could not be done (ENOENT:
 * nothing of the types asked for, EFBIG, ETIMEDOUT, EBUSY, ...).
 *
 * For a read (a READ or an ASK_READ) with error 0, items are what the
 * clipboard holds of the types asked for, and count how many; they are
 * copied.  An item of another type
 * is passed over, one longer than the limit makes the answer EFBIG, and none
 * at all is ENOENT.  For a write, and with an error, items is NULL and
 * count 0.  The text the person cuts leaves its field once its write is
 * answered with 0, and a script's writeText is fulfilled then; a script's
 * execCommand does not wait for the answer.
 *
 * Returns 0, EINVAL, or ENOMEM (the request is then over, as if answered
 * so).  The answer to a request that is over, or that never was, is dropped
 * and reports 0.  Destroying the view ends its requests without a CANCEL:
 * none of them is answered.  (BROWSER_API_VERSION 10: the callback and this
 * call.)
 */
int browser_view_clipboard_answer(struct browser_view *view, uint64_t id, int error, const struct browser_clipboard_item *items, size_t count);

/*
 * Answers the resubmit callback's question of the number id: again nonzero
 * posts the page's form again as it was posted first (after beforeunload),
 * in the same step of the history; 0 leaves the page as it is.  The answer to
 * a question that no longer holds, or that never was, does nothing and
 * reports 0.  Returns 0 or ENOMEM (nothing is then sent).
 * (BROWSER_API_VERSION 20.)
 */
int browser_view_resubmit_answer(struct browser_view *view, uint64_t id, int again);

/*
 * A page that does not respond (the program's question "this page isn't
 * responding: wait or stop"): browser_view_script_busy reports, from any
 * thread and reading only, whether a task of the page's scripts runs now
 * (a script, a timer's callback, a callback of the network, an event's
 * listeners, a microtask checkpoint, the round's layout or parse between
 * them; each of these is a task, not the round as a whole; the iframes'
 * too, and of the iframes of other origins, which run beside the page, the
 * one that has run longest): 1 with its
 * number in *task and how long it has run, in milliseconds, or 0 (both 0)
 * between tasks and in a view of the caller's thread.
 * browser_view_stop_script, on the program's thread, ends the task of that
 * number, and no other running beside it: its scripts stop where they are
 * (no catch nor finally runs, and what it queued is dropped), what it
 * waits for (a synchronous XMLHttpRequest) is woken, and the page stays:
 * its next events and timers run.  It reports 0, ESRCH when that task does
 * not run any more (another may: it is left alone), or ENOTSUP in a view
 * of the caller's thread.
 */
int browser_view_script_busy(const struct browser_view *view, uint32_t *task, uint32_t *milliseconds);
int browser_view_stop_script(struct browser_view *view, uint32_t task);

/*
 * Whether an input of the person waits for the page's scripts
 * (browser_view_input_waiting), from any thread and reading only: 1 with
 * how long the oldest has waited, in milliseconds, or 0 (and 0) when none
 * waits, and always in a view of the caller's thread.  An input waits from
 * the call that gave it to the view (a button, a key, a wheel turn, a
 * scroll, a text) until the script thread ran it; the pointer's move and
 * leave and the focus do not wait.  A program that asks about a page that
 * does not respond asks when a task has run long and an input waits for the
 * answer all the while.
 *
 * A task is a unit of the page's work: a timer's callback, a callback of
 * the network, the dispatch of an event, a microtask checkpoint, or the
 * round's own layout or parse between them (browser_view_script_busy tells
 * the one that runs).
 */
int browser_view_input_waiting(const struct browser_view *view, uint32_t *milliseconds);

/*
 * Commits text as browser_view_commit_text does, for the text input's
 * session the program saw (browser_view_text_session): when the page's
 * session has changed meanwhile (the focus moved), the text is dropped, so
 * that what the input method deletes around the caret is never another
 * field's.
 */
int browser_view_commit_text_in(struct browser_view *view, uint64_t session, const char *text, uint32_t delete_before,
    uint32_t delete_after);

/*
 * Makes an instance of the engine over its options' storage backend; the
 * thread that calls this uses the instance and its views.  Opening it
 * reads the backend's persistent cookies (expired ones are dropped; a
 * record that cannot be read is left out, and only a lack of memory
 * fails).  Whether it succeeds or not, the backend's close is called
 * exactly once (here on failure, by browser_instance_destroy otherwise).
 * Returns 0, EINVAL (options or instance NULL), ENOTSUP (options or the
 * backend's table of another version, or a table missing a call, or no
 * threads given with browser_threads_set), ENOMEM, EAGAIN (its storage
 * thread could not start).  *instance is NULL
 * on failure.
 */
int browser_instance_create(const struct browser_instance_options *options, struct browser_instance **instance);

/*
 * Destroys an instance once its views are destroyed: writes what its
 * backend has not written yet, closes the backend and frees the rest.
 * It may wait up to two seconds for the readers of PDF documents that
 * views of the process have let go to end, and, when a page used WebGPU,
 * for the GPU to finish what those pages had queued.
 * Returns 0, EBUSY (a view of it remains: nothing is done) or EINVAL
 * (NULL).
 */
int browser_instance_destroy(struct browser_instance *instance);

/*
 * The downloads of an instance (BROWSER_API_VERSION 24), for the thread that
 * made it.  A file is saved as "name.part" and moved to "name" when all of it
 * is there, never over a file that is there ("name (1).zip"); a download that
 * fails or is canceled leaves no file.  Destroying the instance cancels those
 * under way.  The list keeps the newest hundred; no history is kept on disk.
 *
 * browser_downloads_read calls each with every download, the newest first,
 * and lets the wake sound again.  Returns 0 (also for an instance without a
 * download folder, which has none), EINVAL or ENOMEM.
 * browser_download_cancel stops one under way (one that has ended stays);
 * browser_download_remove takes an ended one out of the list and leaves its
 * file.  Both return 0, EINVAL, ENOENT (no such download), and remove EBUSY
 * for one under way.
 */
int browser_downloads_read(struct browser_instance *instance, browser_download_each each, void *context);
int browser_download_cancel(struct browser_instance *instance, uint64_t id);
int browser_download_remove(struct browser_instance *instance, uint64_t id);

/* Frees memory the engine handed to the program (browser_view_dump's text); NULL does nothing. */
void browser_free(void *memory);

/* Making and ending a view. */
int browser_view_create(const struct browser_view_options *options, struct browser_view **view);
void browser_view_destroy(struct browser_view *view);

/* Loading: a location (a path, file:, data:, http:, https:) as a new step, a link's target, the history, and stopping. */
int browser_view_load(struct browser_view *view, const char *location);

/*
 * Loads a page's request for a new window (the open_window callback's) as a
 * new step of the view made for it: the request's location, with its method
 * and, for a POST, its body and content type, and the Referer it gives.  The
 * request's strings and body are copied before the call returns.  Returns 0,
 * or EINVAL (a request with no location, a method other than GET and POST,
 * or a content type with a line break) or another errno value as
 * browser_view_load does.  The view's options and BROWSER_API_VERSION are
 * unchanged (a call added).
 */
int browser_view_open(struct browser_view *view, const struct browser_open_request *request);

/*
 * Gives back the number of a request for a new window (struct
 * browser_open_request's window_number) no view was made with.  instance is
 * the one of the view that asked (NULL for the process's default instance).
 * A number of 0, and one given back or taken by a view already, do nothing.
 * From any thread.
 */
void browser_open_drop(struct browser_instance *instance, uint64_t window_number);
int browser_view_follow(struct browser_view *view, const char *target);
int browser_view_go(struct browser_view *view, int steps);
int browser_view_can_go(const struct browser_view *view, int steps);
void browser_view_stop(struct browser_view *view);

/*
 * How far the load under way has come, in thousandths (for a progress
 * shown while a page loads; it only grows during one load): the document
 * being fetched, the scripts and style sheets it names being fetched, and
 * its style sheets waited for before it is shown.  -1 when nothing loads
 * (the page shown is the last one loaded).
 */
int browser_view_load_progress(const struct browser_view *view);

/*
 * A number that changes each time the view comes to a new entry of its
 * history: another page (one that replaced its entry too), a pushState or a
 * fragment's.  Back and Forward, a reload and a replaceState leave it.  A
 * program that keeps a history of visits compares it with the one it saw
 * last.  0 before the first page.
 */
uint64_t browser_view_visit(const struct browser_view *view);

/* The size in pixels. */
int browser_view_resize(struct browser_view *view, unsigned width, unsigned height);

/*
 * The size in pixels, and the device pixels in a CSS pixel (0.25 to 8; otherwise EINVAL): the page is laid out in
 * its CSS pixels at the size divided by the scale, and drawn in device pixels (its devicePixelRatio is the scale).
 * A scale of 0 keeps the one the view has (1 at first).  The view's options and BROWSER_API_VERSION are
 * unchanged (a call added).
 */
int browser_view_resize_scaled(struct browser_view *view, unsigned width, unsigned height, double scale);

/*
 * The color scheme the pages of a view are shown in, which their
 * prefers-color-scheme media queries and matchMedia see: the program
 * tells the system's (light or dark) and tells it again when it changes;
 * a view starts light.  The view's options and BROWSER_API_VERSION are
 * unchanged (a call added).
 */
enum browser_color_scheme {
	BROWSER_COLOR_SCHEME_LIGHT,
	BROWSER_COLOR_SCHEME_DARK
};

void browser_view_set_color_scheme(struct browser_view *view, enum browser_color_scheme scheme);

/*
 * Tells the view whether its page can be seen: a view is visible when it
 * is made.  A hidden view (a tab behind another, say) goes on loading,
 * running its scripts and playing sound, and still calls the title, URL
 * and load callbacks; it commits no new frame, its document.visibilityState
 * is "hidden", it runs no animation frame, and, unless its media is heard,
 * its scripts' timers run at most once a second (and so do its idle
 * callbacks and the events of its animations and transitions).  Shown
 * again it commits a frame at once.  The same value again does nothing.  A
 * program that calls browser_view_settle or browser_view_draw_pixels on a
 * hidden view still gets a frame of the page as it is, except for the
 * frames of other origins in it: those are not committed anew while the view
 * is hidden, and show what they showed last (nothing, when they were loaded
 * hidden).  The view's options and BROWSER_API_VERSION are unchanged (a call
 * added).
 */
void browser_view_set_visible(struct browser_view *view, int visible);

/*
 * The size of the screen the view is on, in CSS pixels, which the pages'
 * screen object and their device-width and device-height media queries
 * see: the program tells it when it knows it and again when it changes;
 * 0 and 0 (the start) is not known, and the pages see their viewport's
 * size.  The view's options and BROWSER_API_VERSION are unchanged (a call
 * added).
 */
void browser_view_set_screen(struct browser_view *view, unsigned width, unsigned height);

/*
 * The state of the program's window for the page's full screen (the
 * fullscreen callback): the program tells it when it answers the callback
 * and again when its window changes.  NONE: not fullscreen.  WINDOW:
 * fullscreen by the program's own choice, not for the page.  PAGE:
 * fullscreen for the page, whose size the program has given the view with
 * browser_view_resize_scaled before it.  REFUSED: the window did not become
 * fullscreen.  (BROWSER_API_VERSION 9: the callback and this call.)
 */
enum browser_fullscreen {
	BROWSER_FULLSCREEN_NONE,
	BROWSER_FULLSCREEN_WINDOW,
	BROWSER_FULLSCREEN_PAGE,
	BROWSER_FULLSCREEN_REFUSED
};

void browser_view_set_fullscreen(struct browser_view *view, enum browser_fullscreen state);

/* The page shown: its location, its title (its location when it has none), and its document's height in pixels. */
const char *browser_view_url(const struct browser_view *view);
const char *browser_view_title(const struct browser_view *view);
double browser_view_document_height(struct browser_view *view);

/* The main loop's side: how long to wait at most for the page's clock (-1: until the wake), and the work due. */
int browser_view_timeout(const struct browser_view *view);
void browser_view_process(struct browser_view *view);

/* How far the page is scrolled, in pixels. */
double browser_view_scroll_y(const struct browser_view *view);

/*
 * The scroll the drawing thread drew the page at last, in pixels (less the
 * shift past an end): in a view of its own threads the one of the last
 * browser_view_render or _render_pixels, which may be ahead of
 * browser_view_scroll_y while the view's thread has not run the program's
 * scroll; in a view of the caller's thread the scroll it draws at now.  The
 * view's options and BROWSER_API_VERSION are unchanged (a call added).
 */
double browser_view_drawn_scroll_y(const struct browser_view *view);

/*
 * The scroll placed by the program.  browser_view_scroll_to places
 * the scroll at a point of the document in pixels, kept inside the
 * document, with no wheel event to the page (the page gets its scroll
 * event in the next rendering update, and scrollend once the program's
 * scrolls stop for a while);
 * browser_view_scroll_range reports how far the page scrolls at most,
 * the document as it is laid out now less the view;
 * browser_view_set_overscroll draws the content shifted by a distance
 * (positive down) without moving the scroll, the gap showing the
 * page's canvas color, at most the view's height either way; the
 * pointer's places do not follow the shift, and a new page starts
 * without it.  The page does not scroll sideways yet: x and dx are
 * not used and the sideways range is 0.  A change calls the redraw
 * callback.  The first two report ENOENT when no page is shown.  In a
 * view of its own threads the drawing shows the scroll at once
 * (frame_wake); the page's state (browser_view_scroll_y, its scripts) takes
 * it when the view's thread runs it.
 */
int browser_view_scroll_to(struct browser_view *view, double x, double y);

/*
 * Tells whether a scroll browser_view_scroll_to placed has not reached what
 * browser_view_scroll_y reports yet: 1 from the call until the view's
 * thread has run it and the program has taken the state it published, 0
 * after, and always 0 for a view that runs on the caller's thread.  While
 * it is 1 the reported scroll is older than the one the program placed.
 */
int browser_view_scroll_pending(const struct browser_view *view);

/*
 * Reports how far the page's scroll has moved, in all since the view was
 * made, only to keep the content it shows in its place while what is above
 * took another size: in CSS pixels, counted in browser_view_scroll_y (in the
 * state the program reads).  A program that moves the scroll itself, a
 * glide's, goes on from where it is and as much more as this grew.
 */
double browser_view_scroll_held(const struct browser_view *view);
int browser_view_scroll_range(struct browser_view *view, double *largest_x, double *largest_y);
int browser_view_set_overscroll(struct browser_view *view, double dx, double dy);

/*
 * Input, in the view's pixels from its top left, with the modifiers
 * held (BROWSER_MOD_*).  The pointer moves, a button
 * (BROWSER_BUTTON_*) is pressed or let go (a press and a release at
 * nearly the same place are a click), the pointer leaves the view,
 * and the wheel turns (distances in pixels, positive is down and
 * right).  A key is pressed (repeat when it is held) or let go: key
 * and code as the DOM names them ("a" and "KeyA", "Enter",
 * "ArrowDown", " " and "Space"), and the UTF-8 text it types ("" when
 * none).  The program gains or loses the focus.  Each reports 0, or
 * an errno value when the page's scripts or its layout failed.
 */
int browser_view_pointer_move(struct browser_view *view, float x, float y, uint32_t modifiers);
int browser_view_pointer_button(struct browser_view *view, float x, float y, int button, int pressed, uint32_t modifiers);
int browser_view_pointer_leave(struct browser_view *view);
int browser_view_wheel(struct browser_view *view, float x, float y, float delta_x, float delta_y, uint32_t modifiers);

/*
 * The wheel turned over a place and the program has scrolled the page for it itself: the page only hears of it, in a
 * wheel event that cannot be canceled, and the view scrolls nothing.  The turns it is told of one after the other add up
 * while the view has not run them.  The arguments and the result are browser_view_wheel's.
 */
int browser_view_wheel_notify(struct browser_view *view, float x, float y, float delta_x, float delta_y, uint32_t modifiers);
int browser_view_key(struct browser_view *view, const char *key, const char *code, const char *text, int pressed, int repeat, uint32_t modifiers);
int browser_view_focus(struct browser_view *view, int focused);

/*
 * What the keys type now into the view's text input, as the program's input
 * method tells it: the characters themselves, kana that an input method
 * converts, or another language's composing (BROWSER_TEXT_MODE_*; a value
 * not known is the first).  In kana input the caret of what takes text is a
 * block over the next character.  The page's scripts do not hear of it.
 * Reports 0, or an errno value as the calls above do.  The view's options and
 * BROWSER_API_VERSION are unchanged (a call added).
 */
#define BROWSER_TEXT_MODE_DIRECT	0U
#define BROWSER_TEXT_MODE_KANA		1U
#define BROWSER_TEXT_MODE_COMPOSE	2U

/* Tells the view what the keys type now. */
int browser_view_text_mode(struct browser_view *view, unsigned mode);

/*
 * Gives up the press under way of the mouse, or of Space, without a click:
 * the page hears no mouseup and no keyup, a capture and a drag in the page
 * (a slider, a list box, a selection) end, and no button is held.  For a
 * program that takes the input away, such as one that hides the view while
 * a button is held.  Reports 0, or an errno value as the calls above do.
 * The view's options and BROWSER_API_VERSION are unchanged (a call added).
 */
int browser_view_cancel_press(struct browser_view *view);

/*
 * Dragging over the view and dropping into the page.  A program that takes
 * drags (drag_text) drags what it was given out of its window, and gives back
 * what comes over the view: browser_view_drag_over at each place of the
 * pointer (in the view's pixels from its top left, with the modifiers held),
 * whose answer is the drag_answer callback; browser_view_drag_leave when the
 * drag left the view; browser_view_drag_drop when it was dropped on it; and
 * browser_view_drag_end when the drag is over, with what was done with it
 * (BROWSER_DRAG_NONE: it was not dropped, or was not started).  flags has
 * BROWSER_DRAG_OWN for the drag the view itself started, still on the same
 * page; any other drag is told of first with browser_view_drag_offer.  Each
 * call reports 0, or an errno value as the calls above do.  (BROWSER_API_VERSION 15: these calls.)
 */
#define BROWSER_DRAG_NONE	0U
#define BROWSER_DRAG_COPY	1U
#define BROWSER_DRAG_MOVE	2U
#define BROWSER_DRAG_LINK	4U

/* A flag of browser_view_drag_over and browser_view_drag_drop. */
#define BROWSER_DRAG_OWN	1U

/*
 * What a drag from outside the view's page brings.  Every pointer is valid
 * during the call only.
 *
 * - types, type_count: the names of the types the drag offers, as its
 *   source gives them, told when it comes over the view.  The page sees the
 *   ones it can be given, without what they hold.
 * - items, count: what was dropped, told before browser_view_drag_drop.
 * - files, file_count: the absolute paths of the files dropped, in place of
 *   items.  The view reads them on another thread, and the page hears of the
 *   drop once they are read.
 */
struct browser_drop {
	const char *const *types;
	size_t type_count;
	const struct browser_clipboard_item *items;
	size_t count;
	const char *const *files;
	size_t file_count;
};

/*
 * Tells the view of a drag from outside its page (another program's, or
 * another view's): with types when it comes over the view, before the first
 * browser_view_drag_over (each time it comes back too), and with items when
 * it was dropped, before browser_view_drag_drop.  The calls that follow for
 * it have no BROWSER_DRAG_OWN.  It is over when it leaves the view or was
 * dropped; browser_view_drag_end is not called for it.  What the page
 * answers is a copy for the source whatever the page says, since the page
 * cannot take the source's data away.  Reports 0, EINVAL (a NULL list with a
 * count), ENOMEM, or an errno value as the calls below do.  The view's
 * options and BROWSER_API_VERSION are unchanged (a call added).
 */
int browser_view_drag_offer(struct browser_view *view, const struct browser_drop *drop);
int browser_view_drag_over(struct browser_view *view, float x, float y, uint32_t modifiers, unsigned flags);
int browser_view_drag_leave(struct browser_view *view);
int browser_view_drag_drop(struct browser_view *view, float x, float y, uint32_t modifiers, unsigned flags);
int browser_view_drag_end(struct browser_view *view, unsigned action);

/*
 * A finger on the view, apart from the pointer: the finger the program calls contact (a number it gives each
 * finger that goes down, never 0, and not used again while the finger is down) goes down, moves, is lifted, or is
 * taken away (BROWSER_TOUCH_*), at a place of the view's pixels from its top left.  The page gets the pointer
 * events of a touch finger (pointerdown, pointermove, pointerup or pointercancel, with the ones that go with
 * them); the finger is the page's own from its first event on, and what the program does with it besides (scroll,
 * zoom) is its own to decide, with browser_view_touch_action.  A tap that the program takes from the fingers' own
 * gesture is told with browser_view_touch_tap, after the finger's up, as the mouse events of a button pressed
 * and let go there (mouseover, mousemove, mousedown, mouseup, click); BROWSER_BUTTON_* is the button (the
 * secondary one for a long press).  A tap is not a pointer event: the page has them from the finger.  Each
 * reports 0, or an errno value when the page's scripts or its layout failed.
 */
#define BROWSER_TOUCH_DOWN	0
#define BROWSER_TOUCH_MOVE	1
#define BROWSER_TOUCH_UP	2
#define BROWSER_TOUCH_CANCEL	3

/*
 * What a finger may do besides the page's events, by the touch-action of the elements under it where it went down
 * (what every one of them allows): the directions the page may scroll in (PAN_DOWN is the page scrolling down, with
 * the finger moving up, as the CSS pan-down; likewise for the others), the pinch zoom and the double tap's zoom.
 * The one with all of them is the auto of CSS.
 */
#define BROWSER_TOUCH_PAN_LEFT		0x01U
#define BROWSER_TOUCH_PAN_RIGHT		0x02U
#define BROWSER_TOUCH_PAN_UP		0x04U
#define BROWSER_TOUCH_PAN_DOWN		0x08U
#define BROWSER_TOUCH_PINCH		0x10U
#define BROWSER_TOUCH_DOUBLE_TAP	0x20U
#define BROWSER_TOUCH_AUTO		0x3FU

int browser_view_touch(struct browser_view *view, int kind, uint32_t contact, float x, float y, uint32_t modifiers);
int browser_view_touch_tap(struct browser_view *view, uint32_t contact, float x, float y, int button, uint32_t modifiers);

/*
 * What the page answered for the finger that went down as contact, in *actions (BROWSER_TOUCH_*): 1 when it has,
 * 0 when it has not yet (in a view of its own threads the answer comes when the view's thread has run the finger's
 * going down and the program has taken the state it published; the last few answers are kept).  A page whose
 * elements have no touch-action but auto answers all of them; browser_view_touch_actions_used tells whether the
 * page shown has any element with another touch-action, and when it has none the answer need not be waited for.
 */
int browser_view_touch_action(const struct browser_view *view, uint32_t contact, unsigned *actions);
int browser_view_touch_actions_used(const struct browser_view *view);

/*
 * A scroll gesture the program runs itself (fingers on the screen or a touch pad's, and the glide after them): the
 * view chooses, where the gesture begins, the scroller it moves, and keeps it until the gesture ends; nothing passes
 * on to the scroller around it meanwhile (one at its end stops there, and the next gesture chooses again).
 *
 * browser_view_scroll_begin begins the program's gesture number gesture (not 0, a new one each time) at a place of
 * the view, toward a distance (dx, dy: pixels, positive scrolls down and right, as the wheel's): the view takes the
 * innermost scroller under the place that can move that way, an element whose overflow lets the person scroll it or
 * the document of a frame, or the page itself when none can.  browser_view_scroll_target reports the view's answer
 * for the gesture in *target: 1 when it has one, 0 when it has not yet (in a view of its own threads the answer comes
 * when the view's thread has run the call and the program has taken the state it published; the last few are kept).
 * BROWSER_SCROLL_TARGET_PAGE is the page's own scroll, which the program places (browser_view_scroll_to and
 * _set_overscroll); BROWSER_SCROLL_TARGET_INNER is another, with where it is scrolled, how far it goes (low to high
 * on each axis; below 0 for one that starts at its far end) and the size it shows, in the view's pixels.  One in a frame
 * of another agent counts from where the gesture began, and its range is only known to end on a side once the gesture
 * came there: the answer then changes, and a program that glides on by itself asks again on the way.
 * browser_view_scroll_by moves the inner scroller of the gesture by a distance, inside its range, and nothing else;
 * one that is gone (removed, or another page shown) does not move.  browser_view_scroll_end ends the gesture.
 *
 * An inner scroller may snap (CSS scroll-snap-type; snaps in the answer): the program does not glide it itself after
 * the fingers lift, but ends the gesture with browser_view_scroll_release and the velocity of the scroll then (pixels
 * a second, positive scrolls down and right; 0 for fingers that rested), and the view moves the scroller to the snap
 * position that a glide of that velocity comes to.  For a scroller that does not snap it ends the gesture as
 * browser_view_scroll_end does.  (BROWSER_API_VERSION 11: the target gained snaps, browser_view_scroll_release added.)
 *
 * BROWSER_SCROLL_TARGET_HELD is the page's own scroll too, which the page may stop: a listener of the wheel that is not
 * passive is on the way from the place up to the window, or the place is in a frame (of the page, or of another agent).
 * A program that scrolls the page itself for a wheel leaves a wheel over a place with this answer to browser_view_wheel;
 * for a wheel it scrolled the page for, it calls browser_view_wheel_notify (declared with browser_view_wheel).
 *
 * browser_view_scroll_begin_pad begins the gesture of a touch pad's fingers, which a page hears as turns of the wheel.
 * (dx, dy) is their first move: the page is told of it at once and may stop it.  The program then gives every move, the
 * first one and the glide's too, to browser_view_scroll_by, and the page hears of all but what it was told of already.
 * For an inner scroller that is before the scroller moves; for the page's own scroll (BROWSER_SCROLL_TARGET_PAGE or
 * _HELD), which the program places, the page only hears of the move.  Where the page stopped the first move, or where
 * nothing scrolls, the answer is an inner scroller of a wide range: each move of it is a turn of the wheel at the gesture's
 * place, as browser_view_wheel's.  (The view's options and BROWSER_API_VERSION are unchanged, a call added.)
 */
#define BROWSER_SCROLL_TARGET_PAGE	0
#define BROWSER_SCROLL_TARGET_INNER	1
#define BROWSER_SCROLL_TARGET_HELD	2

struct browser_scroll_target {
	int kind;
	double x;
	double y;
	double low_x;
	double high_x;
	double low_y;
	double high_y;
	double width;
	double height;
	int snaps;
};

int browser_view_scroll_begin(struct browser_view *view, uint32_t gesture, float x, float y, float dx, float dy);
int browser_view_scroll_begin_pad(struct browser_view *view, uint32_t gesture, float x, float y, float dx, float dy);
int browser_view_scroll_target(const struct browser_view *view, uint32_t gesture, struct browser_scroll_target *target);
int browser_view_scroll_by(struct browser_view *view, uint32_t gesture, float dx, float dy);
int browser_view_scroll_end(struct browser_view *view, uint32_t gesture);
int browser_view_scroll_release(struct browser_view *view, uint32_t gesture, float vx, float vy);

/*
 * An input method: whether the focused element takes its text (1 for a
 * text field, a textarea or an editing host (contenteditable);
 * BROWSER_TEXT_TARGET_SECRET for a password field, which takes committed
 * text but shows no composing), with the caret's rectangle in the view's
 * pixels (x, y, width, height) for the program's text input; the text it
 * is composing, shown at a control's caret underlined without changing
 * the value (an editing host only hears of it in events), gone when
 * empty, with begin and end its cursor's byte offsets (-1 when hidden);
 * and the text it commits, after delete_before and delete_after bytes of
 * UTF-8 around the caret are deleted, which fires input.  Each reports 0,
 * or an errno value when the page's scripts failed.
 */
#define BROWSER_TEXT_TARGET_SECRET	2
int browser_view_text_target(struct browser_view *view, float caret[4]);

/*
 * A field by its purpose: the focus moves, with its ring, to the
 * first control in the document's order that takes text (a text or
 * password field, a textarea), can be focused, is drawn, and whose
 * autocomplete attribute holds the token (ASCII, any case; for
 * example "one-time-code"), and the view scrolls it into view, as Tab
 * would.  The page's focus events fire.  Reports 0 when one has the
 * focus, ENOENT when there is none (the focus stays where it was), or
 * an errno value when the page's scripts or its layout failed.  It is
 * a mutation of the view, not to be called from within one of its
 * callbacks.
 */
int browser_view_focus_field(struct browser_view *view, const char *autocomplete);

/*
 * Looks for words in the page shown, its shadow trees and the frames of its
 * own agent: text is UTF-8, and flags the sum of BROWSER_FIND_*.  The search
 * goes on in browser_view_process, a little at a time, and find_told tells
 * what it finds; it follows the page as it changes and the pages that come
 * after it, until browser_view_find_end.  The places found are painted, and
 * the first from the top of what is shown is marked and scrolled into view.
 * Words of no length find nothing.  Asking again looks for the new words
 * instead.  Reports 0, EINVAL without
 * text, E2BIG for more than 1024 UTF-16 units, or ENOMEM (the search before
 * then goes on).
 */
int browser_view_find(struct browser_view *view, const char *text, unsigned flags);

/* Ends the search of browser_view_find, when there is one.  Reports 0 or an errno value. */
int browser_view_find_end(struct browser_view *view);

/*
 * Marks the next place browser_view_find found, or the one before
 * (backward nonzero), going round at the ends, and scrolls it into view.
 * While the search goes on it waits for its end.  find_told tells which it
 * is.  Reports 0 or an errno value; without a search nothing happens.
 */
int browser_view_find_next(struct browser_view *view, int backward);

/*
 * Ends the search as browser_view_find_end does, and makes the place marked
 * the document's selection, when there is one.
 */
int browser_view_find_select(struct browser_view *view);

/*
 * What an input method reads around the caret: when the focused
 * element takes its text (as browser_view_text_target says), its
 * value as UTF-8 into text (a NUL-ended room of size bytes; a longer
 * value is cut to a part around the caret, at characters' starts),
 * the caret's byte offset in it, what the control is for
 * (BROWSER_TEXT_PURPOSE_*: by its inputmode, else its type) and its
 * hints (BROWSER_TEXT_HINT_*).  The numbers are text-input-v3's.  A
 * password field gives its purpose (a PIN with inputmode numeric) with
 * the hidden and sensitive hints, and no text.
 * Returns 1 with them, 0 when the focus takes no text (or there was
 * no memory).  It also returns 0 after browser_view_commit_text, until
 * the page has taken that text.
 */

#define BROWSER_TEXT_PURPOSE_NORMAL	0
#define BROWSER_TEXT_PURPOSE_DIGITS	2
#define BROWSER_TEXT_PURPOSE_NUMBER	3
#define BROWSER_TEXT_PURPOSE_PHONE	4
#define BROWSER_TEXT_PURPOSE_URL	5
#define BROWSER_TEXT_PURPOSE_EMAIL	6
#define BROWSER_TEXT_PURPOSE_PASSWORD	8
#define BROWSER_TEXT_PURPOSE_PIN	9
#define BROWSER_TEXT_HINT_HIDDEN	0x40U
#define BROWSER_TEXT_HINT_SENSITIVE	0x80U
#define BROWSER_TEXT_HINT_MULTILINE	0x200U

/* Gives what is read around the caret of the focused element, as said above. */
int browser_view_text_context(struct browser_view *view, char *text, size_t size, size_t *cursor, int *purpose, unsigned *hints);

/*
 * The composed text at the focus: its cursor or segment (byte offsets, -1
 * when hidden); an end of -2 (KL_WINDOW_PREEDIT_BARE) is a cursor at begin
 * in text shown without a ground.
 */
int browser_view_compose(struct browser_view *view, const char *preedit, int begin, int end);
int browser_view_commit_text(struct browser_view *view, const char *text, uint32_t delete_before, uint32_t delete_after);

/*
 * The text input's session: a number that changes when the focus
 * moves to another element, when another page is shown, and when the
 * page itself ended what an input method was composing (a click puts
 * it into the value, a script's value drops it).  The program starts
 * its input method's text input again when it changes, so that the
 * input method drops what it was composing too.  A pure query.
 */
uint64_t browser_view_text_session(const struct browser_view *view);

/*
 * The side without a window: the page brought to rest (the page being
 * fetched has arrived, the requests its scripts started have ended (each
 * pass waits for them at most 30 s past budget, then ETIMEDOUT), its timers
 * have run on a virtual clock up to budget milliseconds, and with
 * BROWSER_SETTLE_LAYOUT it is laid out with the images its layout asked
 * for), drawn with the CPU into 0xAARRGGBB pixels
 * whose rows are stride bytes apart, or dumped as text (*text is the
 * program's to free with browser_free).
 *
 * In a view of its own threads each is queued after the program's
 * commands before it and the calling thread waits for the answer, calling
 * the program's callbacks (browser_view_process) as their news comes.  The
 * settle runs the page as a window's runs, on its own clock, until it is
 * at rest: nothing is fetched any more (for at most 30 s past budget, then
 * ETIMEDOUT), and the clock reached budget or, before it, no timer is due
 * by budget, no animation frame waits for a present, no image is on its
 * way and no iframe has a thread; the page as it is then is committed.
 * The animation frames run only when the program's drawing thread tells of
 * presents (browser_view_presented).  The dump is made of the page as it
 * is when the call is taken, and the drawing commits the page as it is
 * then and draws the frame as browser_view_render_pixels does.
 */
int browser_view_settle(struct browser_view *view, double budget, unsigned flags);
int browser_view_draw_pixels(struct browser_view *view, uint32_t *pixels, unsigned width, unsigned height, size_t stride);
int browser_view_dump(struct browser_view *view, enum browser_dump kind, char **text, size_t *length);

/*
 * The GPU side: the device the view draws with from now on (NULL to
 * let the old one go: the view releases what it made on it, and the
 * program may then destroy it), the framebuffers the view keeps for
 * the program's images forgotten (before the program destroys those
 * images, once the drawing into them has finished), and the page laid
 * out now (so that a frame begun cannot fail on the layout).
 *
 * Drawing into a target, the view scrolled as it is: submitted by the
 * view after wait and signalling signal (VK_NULL_HANDLE for none),
 * waited for; or recorded, render pass and all, into a command buffer
 * the program began, which the program submits.  Before the view
 * draws or records again, the work it recorded must have finished
 * (the program waits for its fence).  Both report 0, ENOENT when no
 * page is shown, ENODEV without a GPU, a layout's error, or EIO when
 * a Vulkan call failed (browser_view_gpu_failure says which).
 */
void browser_view_set_gpu(struct browser_view *view, const struct browser_gpu *gpu);
void browser_view_release_targets(struct browser_view *view);
int browser_view_prepare(struct browser_view *view);
int browser_view_draw(struct browser_view *view, const struct browser_target *target, VkSemaphore wait, VkSemaphore signal);
int browser_view_record(struct browser_view *view, const struct browser_target *target, VkCommandBuffer commands);
void browser_view_gpu_failure(const struct browser_view *view, struct browser_gpu_failure *failure);

/*
 * Says that the program is about to give a view of the process a device
 * (nonzero), or that none comes after all (0), so that a script that asks for
 * a GPU context before the window is open waits a moment for it instead of
 * being refused.  browser_view_set_gpu ends the wait.  Any thread.  The
 * view's options and BROWSER_API_VERSION are unchanged (a call added).
 */
void browser_expect_gpu(int expected);

/*
 * Makes the view's renderer ready, on the GPU browser_view_set_gpu gave,
 * for targets of a format (8-bit UNORM) left in a layout, before the first
 * frame is drawn: its pipelines and its atlas are made now, so that the
 * first drawing does not wait for them and a GPU that cannot draw is known
 * before a window is shown.  A later target of another format or layout
 * makes the renderer again at its drawing.  It may be called on any
 * thread after browser_view_set_gpu, before or between the drawings
 * (the view holds its drawing lock while it makes them).  Reports
 * 0, ENODEV without a GPU, EINVAL for VK_FORMAT_UNDEFINED, or EIO when a
 * Vulkan call failed (browser_view_gpu_failure says which).  The view's
 * options and BROWSER_API_VERSION are unchanged (a call added).
 */
int browser_view_prepare_gpu(struct browser_view *view, VkFormat format, VkImageLayout new_layout);

/*
 * Tells the view whether the drawing it last recorded (browser_view_render
 * or browser_view_record) was submitted to the GPU (submitted nonzero) or
 * not (0: the program did not submit it, or the submission failed).  The
 * view keeps the pictures it drew of the page's groups only for a frame
 * that was submitted, so a program that records frames calls it once for
 * each, after its submission, before the view records the next frame; one
 * that never calls it only gives up the reuse of those pictures.
 * browser_view_draw submits for itself and needs no call.  A call added.
 */
void browser_view_submitted(struct browser_view *view, int submitted);

/*
 * For tests only: turns the groups the page turns (those with a CSS
 * transform) further by degrees about their own origin at each drawing
 * that follows, as if their transform were that much more rotated; the
 * page itself is not changed.  0 (the default) draws the page as it is.
 * A call added.
 */
void browser_view_turn_groups(struct browser_view *view, float degrees);

/*
 * An image of the page shown: its pixels, premultiplied 0xAARRGGBB
 * words, width by height without padding, and the absolute URL of its
 * source (empty when its element has none).  browser_view_image_at
 * copies the image a press at a place of the view would drag: an <img>
 * the pointer hits there, unless it is not draggable or the page canceled
 * the press under way (0, ENOENT when none is there, or ENOMEM), and
 * browser_view_image_release frees what it gave.  The view's options and
 * BROWSER_API_VERSION are unchanged (a call added).
 */
struct browser_image {
	uint32_t *pixels;
	int width;
	int height;
	char *url;
};

int browser_view_image_at(struct browser_view *view, float x, float y, struct browser_image *image);
void browser_view_image_release(struct browser_image *image);

/*
 * An offscreen image of the engine's own, for a program without a
 * window: a device of its own with one image of a size, the GPU and
 * the target to give a view, and the image read back into 0xAARRGGBB
 * pixels (rows stride bytes apart) once a view has drawn into it.
 * The view lets the offscreen's GPU go before the offscreen is
 * destroyed.  A failure is EIO with the Vulkan call in *failure.
 */
int browser_offscreen_create(unsigned width, unsigned height, struct browser_offscreen **offscreen, struct browser_gpu_failure *failure);
void browser_offscreen_target(const struct browser_offscreen *offscreen, struct browser_gpu *gpu, struct browser_target *target);
int browser_offscreen_read(struct browser_offscreen *offscreen, uint32_t *pixels, size_t stride, struct browser_gpu_failure *failure);
void browser_offscreen_destroy(struct browser_offscreen *offscreen);

/* The process-wide settings of the engine: the certificate authorities trusted besides the system's (https). */
int browser_add_ca_file(const char *path);

/*
 * The script tools of the test suites (the /usr/bin/browser modes --js,
 * --dump=ast and --dump=code): a JavaScript file run in a realm of
 * its own with print, or its syntax tree or its compiled code written
 * to standard output, as strict code or a module when the flags say
 * so.  A syntax error, what the engine does not support yet, or an
 * uncaught exception is written to standard error.  stack_base is the
 * caller's outermost frame, as for a view.  Returns the program's
 * exit status: 0, 1 for a script that failed, 2 for a misuse.
 */
#define BROWSER_SCRIPT_STRICT		0x01U
#define BROWSER_SCRIPT_MODULE		0x02U
#define BROWSER_SCRIPT_LAZY_ALL		0x04U

/* What a script tool does with the file: runs it, or writes its syntax tree, its code or its tokens. */
enum browser_script_tool {
	BROWSER_SCRIPT_RUN,
	BROWSER_SCRIPT_DUMP_AST,
	BROWSER_SCRIPT_DUMP_CODE,
	BROWSER_SCRIPT_DUMP_TOKENS,
	BROWSER_SCRIPT_DUMP_CODE_FULL,
	BROWSER_SCRIPT_DUMP_AST_POSITIONS,
	BROWSER_SCRIPT_DUMP_AST_FUNCTIONS
};

/* Runs a script tool on a file. */
int browser_script_tool(enum browser_script_tool tool, const char *path, unsigned flags, const void *stack_base);

#ifdef __cplusplus
}
#endif

#endif
