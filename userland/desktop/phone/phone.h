/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Phone: the application that puts a person's messages (SMS, MMS, RCS) and
 * calls (the line's and VoIP) in one timeline.
 *
 * The contacts and their timelines are kept under ~/Documents/Phone, one file
 * for each contact and for each item (store.c), so that a folder synchronized
 * with the cloud keeps them without conflicts.  Messages go out and come in,
 * and calls are made, through the compositor's phone (kl_system_phone_*),
 * whose backend the desktop chooses.
 *
 * The view (view.c) draws a frame with libkeiland's canvas and widgets and
 * knows nothing of the window or the compositor -- what the user asks of
 * the phone it queues as requests the window takes -- so that the host
 * tests draw it into a picture; the window (main.c) feeds it the input.
 */

#ifndef PHONE_PHONE_H
#define PHONE_PHONE_H

#include <keiland/keiland.h>
#include "userland/desktop/panes/panes.h"

#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* What a timeline item is: a message, a call, a picture or another file. */
enum ph_kind {
	PH_TEXT,
	PH_CALL,
	PH_PHOTO,
	PH_FILE
};

/* The way an item went: the carrier's messages, RCS, the line's call, or a VoIP call. */
enum ph_channel {
	PH_SMS,
	PH_MMS,
	PH_RCS,
	PH_LINE,
	PH_VOIP
};

/* An item's state, as its file keeps it (State:). */
enum ph_state {
	PH_STATE_NONE,
	PH_STATE_UNREAD,
	PH_STATE_READ,
	PH_STATE_SENDING,
	PH_STATE_SENT,
	PH_STATE_DELIVERED,
	PH_STATE_FAILED,
	PH_STATE_ANSWERED,
	PH_STATE_MISSED,
	PH_STATE_NO_ANSWER,
	PH_STATE_UNKNOWN,	/* a text the phone may or may not have sent */
	PH_STATES
};

/*
 * One item of a timeline: its kind and channel, whether it went out, the day
 * and time it happened (as words, and as a time), its state, and its text --
 * a message's words, a file's name, a picture's caption (NULL for none) --
 * with a detail: a message's state ("Delivered"), a call's length (NULL for a
 * call not answered), a file's type and size.  path is its file.  A message
 * of the paired phone has its source ("bt:<address>:map:<key>", NULL for
 * none), the other side's name as the phone gave it (NULL for none), whether
 * its time was not known (partial) and whether its words were cut; extra
 * holds the header's lines this program does not know, written back as they
 * were.  serial names the item for this run of the program (its index may
 * move).
 *
 * The strings are the store's (store.c), allocated for each item.
 */
#define PH_MEDIA_MAX 16U

/* A receive operation owns these permanent paths until released. */
struct ph_received {
	char *paths[PH_MEDIA_MAX];
	unsigned video[PH_MEDIA_MAX];
	size_t count;
};

struct ph_item {
	enum ph_kind kind;
	enum ph_channel channel;
	int outgoing;
	time_t date;
	enum ph_state state;
	char *day;
	char *time;
	char *text;
	char *detail;
	char *path;
	char *source;
	char *name;
	char *extra;
	int partial;
	int truncated;
	unsigned long serial;
	char *media[PH_MEDIA_MAX];
	unsigned media_video[PH_MEDIA_MAX];
	size_t media_count;
};

/*
 * One contact: its ID (the name of its file and of its folder of items), the
 * name, the number, the initials and color of the picture standing for the
 * person, the messages not read, and the timeline (oldest first; the array
 * allocated, item_capacity its room).  conversation is 1 for a number's
 * conversation without a contact's file: its ID is its folder, "n" and the
 * digits or "a" and the sender's bytes in hexadecimal.
 */
struct ph_contact {
	int conversation;
	int phone_named;
	char *id;
	char *name;
	char *number;
	char initials[8];
	kl_color color;
	unsigned unread;
	struct ph_item *items;
	size_t item_count;
	size_t item_capacity;
};

/* The actions of the menu, the keys and the buttons. */
#define PH_ACTION_SEND		1U
#define PH_ACTION_CALL		2U
#define PH_ACTION_ATTACH	3U
#define PH_ACTION_QUIT		4U
#define PH_ACTION_ADD		5U	/* the form of a new contact */
#define PH_ACTION_SAVE		6U	/* the new contact saved */
#define PH_ACTION_READ		7U	/* a contact's messages read */
#define PH_ACTION_CANCEL	8U
#define PH_ACTION_SYNC		9U
#define PH_ACTION_OPEN_MEDIA 10U
#define PH_ACTION_ATTACH_MEDIA	11U	/* photos and videos from the library (the media picker) */
#define PH_ACTION_ATTACH_CHOICES	12U	/* the plus's two choices shown or hidden */
#define PH_ACTION_CALL_ANSWER	13U	/* the paired phone's ringing call answered */
#define PH_ACTION_CALL_HANGUP	14U	/* its call refused or ended */
#define PH_ACTION_CALL_KEY	15U	/* a keypad's key sent as DTMF (the request's key) */
#define PH_ACTION_CALL_SWAP	16U	/* the held and the active calls swapped */
#define PH_ACTION_EDIT		17U	/* the form of the contact shown, filled (a number's conversation: of a new contact) */
#define PH_ACTION_DELETE	18U	/* the contact shown removed, after asking; its messages stay */
#define PH_ACTION_COPY		19U	/* the words of the message under the context menu */
#define PH_ACTION_COPY_LINK	20U	/* the link under the context menu */
#define PH_ACTION_OPEN_LINK	21U	/* a link clicked (the request's path), opened in the browser */

/* The most bubbles and lines of links of one frame the view keeps for a press. */
#define PH_SPOTS_MAX		128U

/* The most requests the view queues for the window between two frames. */
#define PH_REQUESTS_MAX		8U

/* Something the view asks of the window: the action and the contact it is about. */
struct ph_request {
	unsigned action;
	long contact;
	/* A copied original path survives timeline updates before the action is serviced. */
	char path[4096];
	int video;
	/* A keypad's key (PH_ACTION_CALL_KEY). */
	char key[4];
};

/*
 * One message of the paired phone as libkeiland gives it: the phone's
 * address, its key (16 hexadecimal digits, or "-" when its time was not
 * known), whether it went out, its time, the other side's number and name
 * (empty for none), whether the phone has it read and cut it, and its words.
 */
struct ph_phone_message {
	enum ph_channel channel;
	const char *address;
	const char *key;
	int outgoing;
	time_t date;
	const char *peer;
	const char *name;
	int read;
	int truncated;
	const char *text;
};

/* What the store made of a phone's message: a new file, one it had, or one of its own it had without the key (its source added). */
#define PH_MERGE_NEW		0
#define PH_MERGE_KNOWN		1
#define PH_MERGE_OVERLAID	2

/* The longest number key, with its NUL, and the country code used when none is set. */
#define PH_NUMBER_KEY_MAX	264U
#define PH_COUNTRY_DEFAULT	"81"

/*
 * How far a paired phone was brought in (sync/bt-<address>.state): the
 * messages since a time and the last deep synchronisation, the last whole
 * reading of the phone's contacts, and the calls since a time (UNIX seconds,
 * 0 for none).
 */
struct ph_sync_marks {
	int64_t messages_since;
	int64_t deep_at;
	int64_t contacts_at;
	int64_t calls_since;
};

/* The longest the contacts' filter keeps, with its NUL. */
#define PH_FILTER_MAX		64U

/*
 * The view's state: the search field and its filter, the message being
 * written, the scrolls of the contacts and of the timeline, the contact shown
 * (-1 for none), whether a narrow window shows the timeline instead of the
 * contacts (and whether the last frame was narrow), whether the view stands
 * on the compositor's glass (cards with the desktop between), whether the
 * timeline goes to its end at the next frame, the contacts whose messages
 * were read (a bit each of the first 32), the notice shown at the bottom
 * until a time, whether the paired phone takes no text to send (the send
 * button grey), and whether the program is to end.
 */
/* A finite draft keeps ordinary file paths and stays bound to a stable contact ID. */
#define PH_DRAFT_MAX 16U
struct ph_attachment {
	char *path;
	char *contact;
	int video;
	int temporary;
};


/* The words written to a contact and not sent, kept while another contact is shown. */
#define PH_WRITTEN_MAX 16U
struct ph_written {
	char *contact;
	char *text;
};

/*
 * A message's bubble, or one line of a web link in it, as last drawn: its
 * place, the item (by its serial), and the link's bytes in the item's words
 * (length 0 for a bubble).
 */
struct ph_spot {
	struct kl_rect rect;
	unsigned long serial;
	size_t start;
	size_t length;
};

struct ph_view {
	struct kl_field search;
	int search_focus;	/* whether Ctrl+F was pressed: the search field takes the keyboard at the next frame, its words selected */
	struct kl_field message;
	struct kl_scroll contacts_scroll;
	struct kl_scroll timeline_scroll;

	/*
	 * The heights of the shown timeline's items, measured once in a frame
	 * and used again to place them (item_heights_room entries allocated;
	 * NULL until the first timeline, freed with the view).
	 */
	int *item_heights;
	size_t item_heights_room;
	long selected;
	int opened;
	int narrow;
	int glass;
	int to_end;
	const char *notice;
	char notice_text[512];
	uint64_t notice_until;
	int adding;
	int adding_focus;	/* whether the form just opened: its first field takes the keyboard at the next frame */
	int editing;		/* whether the form changes the contact shown (1) or makes a new one (0) */
	char *editing_id;	/* the ID of the contact the form changes (allocated; its row may move while the form is open) */
	char *delete_id;	/* the ID of the contact the removal asks about (allocated; NULL when nothing is asked) */
	int delete_focus;	/* whether the question just opened: Cancel takes the keyboard at the next frame */
	struct kl_field new_name;
	struct kl_field new_number;
	struct ph_request requests[PH_REQUESTS_MAX];
	size_t request_count;
	struct ph_attachment attachments[PH_DRAFT_MAX];
	size_t attachment_count;
	struct ph_written written[PH_WRITTEN_MAX];
	size_t attachment_page;
	/* The plus's card of two choices (photos and videos, or a file) is shown. */
	int attach_choices;

	/*
	 * The paired phone's calls as libkeiland tells them, its hands-free
	 * unit, when the call on started (0: none is on), and whether the
	 * call's keypad shows.
	 */
	struct kl_phone_call calls[KL_PHONE_CALLS_MAX];
	size_t call_count;
	struct kl_phone_hf hf;
	uint64_t call_since_us;
	int keypad;
	int cannot_send;
	int quit;

	/* The bubbles and links of the last frame, and the words and link the context menu is about (allocated, or NULL). */
	struct ph_spot spots[PH_SPOTS_MAX];
	size_t spot_count;
	char *menu_text;
	char *menu_link;

	/* Resizable contacts sidebar width state and divider interaction. */
	struct pn_panes panes;

	/*
	 * Previous timeline layout state used to keep the first visible item
	 * or bottom edge in place when the conversation width changes.
	 */
	int timeline_valid;
	long timeline_contact;
	size_t timeline_count;
	int timeline_width;
	int timeline_content;
	int timeline_has_heights;
};

/* The contacts and their timelines (store.c). */
const struct ph_contact *ph_contacts(size_t *count);
/*
 * One import of an MMS's media into the library (receive.c): the next in the
 * window's list, the temporary folder and originals written apart, their
 * hashes and which are videos, how many, the compositor's request (0: not
 * begun), the item whose media they are (its serial), the synchronisation's
 * request it came in (0: none), and whether it was sent from here.
 */
/* An import's path and hash rooms: photos.h's PH_PATH_MAX and PH_HASH_SIZE (receive.c checks they agree). */
#define PH_IMPORT_PATH_MAX 1024U
#define PH_IMPORT_HASH_SIZE 65U

struct ph_import {
	struct ph_import *next;
	char directory[64];
	char temporary[PH_MEDIA_MAX][PH_IMPORT_PATH_MAX];
	char hashes[PH_MEDIA_MAX][PH_IMPORT_HASH_SIZE];
	unsigned video[PH_MEDIA_MAX];
	size_t count;
	uint32_t request;
	unsigned long serial;
	uint32_t sync_request;
	int sending;
};

int ph_receive_media(struct kl_system *system, int descriptor, struct ph_received *received);
int ph_import_prepare(int descriptor, struct ph_import **import);
int ph_import_begin(struct kl_system *system, struct ph_import *import);
int ph_import_finish(struct ph_import *import, int error, int metadata, struct ph_received *received);
void ph_import_free(struct ph_import *import);
void ph_received_release(struct ph_received *received);
int ph_store_media(long contact, size_t item, const struct ph_received *received);
/* The pictures of the files, made by keiland-preview in its sandbox (photos/decode.c). */
struct preview_picture;
int ph_preview(const char *path, int side, int cover, struct kl_image *image);
void ph_preview_adopt(struct preview_picture *picture, struct kl_image *image);

int ph_store_open(const char *root);
/* Sorts the contacts, the latest first; *selected follows its contact. */
void ph_store_sort(long *selected);
/* Makes every item's day and time as words again when today is another day, or the time zone another: 1 when they were made (the window is drawn again). */
int ph_store_redate(time_t now);
void ph_store_close(void);
int ph_store_add_contact(const char *name, const char *number, long *index);
/* Changes a contact's name and number, its file written again; EINVAL without a number, EEXIST when another conversation has the number, or an errno value (nothing changed). */
int ph_store_change_contact(long contact, const char *name, const char *number);
/* Removes a contact's file and keeps its messages as the number's conversation; EINVAL for a conversation without a contact, or an errno value (nothing changed). */
int ph_store_remove_contact(long contact);
long ph_store_find_number(const char *number);
int ph_store_add_item(long contact, enum ph_kind kind, enum ph_channel channel, int outgoing, time_t date, enum ph_state state, const char *text, const char *detail, size_t *item);
int ph_store_set_state(long contact, size_t item, enum ph_state state, const char *detail);
int ph_store_mark_read(long contact);
const char *ph_channel_word(enum ph_channel channel);
void ph_store_set_country(const char *code);
int ph_number_key(const char *number, char *key, size_t size);
long ph_store_conversation(const char *number, const char *name, int create);
int ph_store_phone_message(const struct ph_phone_message *message, long *contact, size_t *item, int *merge);
int ph_store_find_serial(unsigned long serial, long *contact, size_t *item);
int ph_store_sync_load(const char *address, struct ph_sync_marks *marks);
int ph_store_sync_save(const char *address, const struct ph_sync_marks *marks);
int ph_phonebook_prune_plan(const char *const *current, size_t current_count, const char *const *received, size_t received_count, const char *const *missing, size_t missing_count, int complete, unsigned capped, unsigned char *remove, unsigned char *missing_next);
void ph_phonebook_sort_keys(const char **keys, size_t count);
int ph_phonebook_forget(const char *copy_address, const struct kl_phone_link *link);

/* The isolated imported phonebook and its UI-thread number index. */
int ph_phonebook_open(const char *root);
void ph_phonebook_close(void);
int ph_phonebook_reindex(void);
const char *ph_phonebook_name(const char *number);
int ph_phonebook_begin(void);
int ph_phonebook_put(const char *address, const struct kl_phone_item *item);
int ph_phonebook_end(const char *address, int complete, unsigned capped);
int ph_phonebook_link(const struct kl_phone_link *link);
const char *ph_store_phone_name(const char *number);
void ph_store_apply_phone_names(void);
long ph_store_withheld_conversation(int create);
int ph_store_phone_call(const char *address, const struct kl_phone_item *call);

/* Unsent media drafts and dropped URI/text data (media.c). */
int ph_draft_add(struct ph_view *view, const char *path, const char *contact, int temporary);
void ph_draft_remove(struct ph_view *view, size_t index);
void ph_draft_release(struct ph_view *view);
size_t ph_draft_count(const struct ph_view *view, const char *contact);
int ph_draft_mime(const struct ph_view *view, const char *contact, const char *caption, int *descriptor);
void ph_draft_clear(struct ph_view *view, const char *contact);
int ph_draft_text(struct ph_view *view, const char *text, size_t length);
int ph_draft_uris(struct ph_view *view, const char *text, size_t length, const char *contact);

/* The view (view.c). */
int ph_view_init(struct ph_view *view);
void ph_view_release(struct ph_view *view);
void ph_view_select(struct ph_view *view, long index);
void ph_view_action(struct ph_view *view, unsigned action, uint64_t now_us);
void ph_view_key(struct ph_view *view, uint32_t key, unsigned modifiers, uint64_t now_us);
void ph_view_draw(struct ph_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height, uint64_t now_us);
size_t ph_view_panels(struct ph_view *view, int width, int height, struct kl_glass_panel *panels, size_t capacity);
int ph_view_wait(const struct ph_view *view, uint64_t now_us);
int ph_view_media_follow(void);
int ph_view_media_busy(void);
int ph_view_take_request(struct ph_view *view, struct ph_request *request);
void ph_view_notice(struct ph_view *view, const char *message, uint64_t now_us);
/* The name a contact is shown by (Phone's own conversations named in the user's language). */
const char *ph_contact_name(const struct ph_contact *contact);
/* Puts the latest conversation first, the row shown staying the same conversation; 1 when it moved. */
int ph_view_sort(struct ph_view *view);
/* Takes a right press at a place (in the view's units): 1 when a message is there, its words and link kept for the menu. */
int ph_view_context(struct ph_view *view, double x, double y);
/* The row of the contact the form changes, or -1 when it is no longer there. */
long ph_view_editing_row(const struct ph_view *view);
/* How the menu shows an action (KL_ACTION_* bits) for the contact shown. */
unsigned ph_view_action_state(const struct ph_view *view, unsigned action);
/* Moves what waits for a contact (its unsent words and files) to its new ID. */
void ph_view_rename_contact(struct ph_view *view, const char *old_id, const char *new_id);
/* Drops what waits for a contact whose row (at index) went away, and keeps the row shown in step. */
void ph_view_forget_contact(struct ph_view *view, const char *id, long index);

/* The log for the tests (main.c, and the host tests' own). */
void ph_log(const char *format, ...);

#endif
