/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The installer: a wizard of one window that puts the system on a disk of
 * this computer.  It runs as root: the desktop starts it so once the
 * person has allowed it (klsudo, the admin action "installer"), and it
 * starts itself through klsudo when it is started as anyone else.  What
 * it learns of the disks, the releases it offers, the download of the
 * system and every write it asks for go through its helper,
 * installer-helper, which it starts as a child process and talks to
 * through its standard input and output, a line at a time (admin/plan.h,
 * admin/probe.h, admin/payload.h, admin/session.h): the installer itself
 * never opens a disk, and stays answering while the helper works.  The files share this header: main.c (the window,
 * its input and the log the tests read), helper.c (the helper's
 * processes and their lines), catalog.c (the index of what can be
 * installed and the choice of it), disk.c (the disks as the probe told
 * them, and the rules of what may be chosen), flow.c (the screens' order,
 * their checks and the requests) and screens.c (the drawing).
 */

#ifndef USERLAND_DESKTOP_INSTALLER_INSTALLER_H
#define USERLAND_DESKTOP_INSTALLER_INSTALLER_H

#include "userland/desktop/paths.h"
#include "userland/base/passkey/recovery.h"

#include <keiland/keiland.h>

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* Where the installed system has sudo, as the index's setid records name it; without it root takes the user's password. */
#define INST_SUDO		"/usr/bin/sudo"

/* The helper, the index and the licences of the system it downloaded, and klsudo. */
#define INST_HELPER		KEILAND_LIBEXECDIR "/installer-helper"
#ifndef INST_INDEX
#define INST_INDEX		"/run/installer-helper/index"
#endif
/* The licences the index names, which the helper took out of the system downloaded: a file each, by its place. */
#ifndef INST_LICENSES
#define INST_LICENSES		"/run/installer-helper/licenses"
#endif
#define INST_KLSUDO		KEILAND_BINDIR "/klsudo"
#define INST_ACTION		"installer"

/* The running system's passkey, which makes the line of a Secure PIN, and the node of its security chip. */
#define INST_PASSKEY		"/usr/sbin/passkey"
#ifndef INST_SECURITY_NODE
#define INST_SECURITY_NODE	"/dev/security0"
#endif

/* The most bytes of a Secure PIN's line of /etc/passkey (admin/plan.h's), with its NUL, and of passkey's word. */
#define INST_SECURE_LINE_SIZE	1101U
#define INST_WORD_MAX		32U

/* The most releases offered, and the longest tag and date of one (with its NUL). */
#define INST_RELEASES_MAX	32U
#define INST_TAG_MAX		128U
#define INST_DATE_MAX		32U

/* The most disks, partitions, accounts, units, items and licences the installer keeps. */
#define INST_DISKS_MAX		32U
#define INST_PARTS_MAX		256U
#define INST_ACCOUNTS_MAX	128U
#define INST_UNITS_MAX		128U
#define INST_ITEMS_MAX		192U
#define INST_LICENSES_MAX	32U
#define INST_ITEM_UNITS_MAX	8U
#define INST_DEPENDENCIES_MAX	32U

/* The longest names, labels, GUIDs and digests (with their NUL). */
#define INST_NAME_MAX		64U
#define INST_LABEL_MAX		128U
#define INST_PATH_MAX		256U
#define INST_GUID_MAX		40U
#define INST_DIGEST_MAX		72U
#define INST_DEVICE_MAX		40U

/* The longest line from the helper, a request to it, and a line of the screens' messages. */
#define INST_LINE_MAX		4096U
#define INST_REQUEST_MAX	12288U
#define INST_MESSAGE_MAX	256U

/* The most entries a table an installation takes may hold, and the partitions it makes in a free space. */
#define INST_ENTRIES_MAX	16U
#define INST_NEW_PARTS		3U

/* The most partitions marked for deletion: a table has no more. */
#define INST_REMOVED_MAX	16U

/* The most free ranges of a disk: one more than its partitions. */
#define INST_ROOMS_MAX		(INST_PARTS_MAX + 1U)

/* The changes written (the deletions and what was made), and the states the helper reported, that S10 lists. */
#define INST_WRITES_MAX		20U
#define INST_STATES_MAX		8U

/* The alignment of the partitions the installer makes, and a new ESP. */
#define INST_MIB		(1024ULL * 1024ULL)
#define INST_GIB		(1024ULL * INST_MIB)
#define INST_ESP_BYTES		(512ULL * INST_MIB)

/* The spare room a root keeps. */
#define INST_ROOT_SPARE		INST_GIB

/*
 * The longest list of default packages, and the room they take on the
 * root besides the units: Chromium, the default, is about 420 MiB
 * installed.  The files sysinst downloads are removed from the new root's
 * package cache when the packages are installed, and the allowance keeps a
 * margin.  The helper keeps the same allowance (SESSION_PACKAGES_BYTES).
 */
#define INST_PACKAGES_MAX	256U
#define INST_PACKAGES_BYTES	(512ULL * INST_MIB)

/* The screens, in the order of the wizard (S1a between S1 and S2, S7a, S7b, S7c and S7d between S7 and S8). */
enum inst_screen {
	INST_S1 = 0,
	INST_S1A,
	INST_S2,
	INST_S3,
	INST_S4,
	INST_S7,
	INST_S7A,
	INST_S7B,	/* the PIN */
	INST_S7C,	/* the password */
	INST_S7D,	/* the recovery code of a user without a password */
	INST_S8,
	INST_S9,
	INST_S10,
	INST_S11,
	INST_SCREENS
};

/* The dialogs a screen may show over itself. */
enum inst_dialog {
	INST_DIALOG_NONE = 0,
	INST_DIALOG_CANCEL,
	INST_DIALOG_DELETE,
	INST_DIALOG_DROP_DESKTOP,
	INST_DIALOG_DROP_FIRMWARE,
	INST_DIALOG_START,
	INST_DIALOG_STOP
};

/* What the PIN's page says: under its field, or (the last two) above its card. */
enum inst_pin_note {
	INST_PIN_QUIET = 0,
	INST_PIN_AGAIN,
	INST_PIN_SHAPE,
	INST_PIN_DIFFER,
	INST_PIN_MAKING,	/* the security chip works on the line of a Secure PIN */
	INST_PIN_CHIP		/* it could not; pin_word says why */
};

/* What the helper says of a file a FAT may hold: no, yes, or unknown (taken as yes). */
enum inst_answer {
	INST_NO = 0,
	INST_YES,
	INST_UNKNOWN
};

/* What a request to the helper is waiting for. */
enum inst_job {
	INST_JOB_NONE = 0,
	INST_JOB_PROBE,
	INST_JOB_INSTALL,
	INST_JOB_CANCEL,
	INST_JOB_RELEASES,
	INST_JOB_DOWNLOAD,
	INST_JOB_SECURE_PIN	/* passkey makes the line of a Secure PIN */
};

/* A release offered: its tag, its publication date and the size of its system. */
struct inst_release {
	char tag[INST_TAG_MAX];
	char date[INST_DATE_MAX];
	uint64_t bytes;
};

/*
 * One partition, as the probe told it: its disk's registration number,
 * its slot, its sectors, type, PARTUUID and attributes; the device the
 * kernel made of it and what it holds; and, for a FAT or an ESP, its
 * free room and the files that make it another system's.
 */
struct inst_part {
	uint32_t disk;
	unsigned slot;
	uint64_t start;
	uint64_t sectors;
	char type[INST_GUID_MAX];
	char partuuid[INST_GUID_MAX];
	uint64_t attributes;
	char device[INST_DEVICE_MAX];
	char fstype[INST_NAME_MAX];
	char fsuuid[INST_NAME_MAX];
	int mounted;
	int swap;
	char name[INST_LABEL_MAX];
	char fslabel[INST_LABEL_MAX];
	int fat;
	uint64_t fat_free;
	enum inst_answer cfg;
	enum inst_answer boot_loader;
	enum inst_answer zedbsd_loader;
};

/*
 * One disk, as the probe told it, with the partitions that follow its
 * record in the probe's list.
 */
struct inst_disk {
	char name[INST_DEVICE_MAX];
	uint32_t registration;
	char kind[16];
	uint32_t sector_bytes;
	uint64_t sectors;
	unsigned flags;
	int live;
	char table[8];
	unsigned restrictions;
	unsigned entries;
	char digest[INST_DIGEST_MAX];
	unsigned first_part;
	unsigned part_count;
};

/* One account of the running system, as the probe told it. */
struct inst_account {
	char name[INST_NAME_MAX];
	long uid;
};

/* What one probe found: the firmware, the memory, the system's name, its accounts, the disks and their partitions. */
struct inst_probe {
	int uefi;
	uint64_t memory;
	char system_name[INST_NAME_MAX];
	struct inst_account account[INST_ACCOUNTS_MAX];
	unsigned account_count;
	struct inst_disk disk[INST_DISKS_MAX];
	unsigned disk_count;
	struct inst_part part[INST_PARTS_MAX];
	unsigned part_count;
};

/* One unit of the index: its name, label, group, size and what it needs. */
struct inst_unit {
	char name[INST_NAME_MAX];
	char label[INST_LABEL_MAX];
	char group[16];
	uint64_t bytes;
	uint64_t entries;
	unsigned dependency[INST_DEPENDENCIES_MAX];
	unsigned dependency_count;
};

/*
 * One item of the page of what to install: its id, the item it is under
 * (-1 at the top), its default (0 off, 1 on, 2 required), its label, the
 * units it installs (none for a heading), and whether the person chose it.
 */
struct inst_item {
	char id[INST_NAME_MAX * 2U];
	int parent;
	int fallback;
	char label[INST_LABEL_MAX];
	unsigned unit[INST_ITEM_UNITS_MAX];
	unsigned unit_count;
	int chosen;
};

/* One licence file of the firmware: its package and its path in the live system. */
struct inst_license {
	char package[INST_NAME_MAX];
	char path[INST_PATH_MAX];
};

/*
 * The index of what can be installed (/opt/installer/index), read once at
 * the start, and the units the items chosen install with what they need.
 * sudo_unit names the unit sudo is in, and is empty when none has it.
 */
struct inst_catalog {
	int read;
	int error;
	struct inst_unit unit[INST_UNITS_MAX];
	unsigned unit_count;
	struct inst_item item[INST_ITEMS_MAX];
	unsigned item_count;
	struct inst_license license[INST_LICENSES_MAX];
	unsigned license_count;
	char sudo_unit[INST_NAME_MAX];
	int closure[INST_UNITS_MAX];
	uint64_t chosen_bytes;
	uint64_t chosen_entries;
};

/*
 * A partition named by what cannot be mistaken for another one's: its
 * disk's registration number, its first sector, its size and its
 * PARTUUID (admin/plan.h's tuple).
 */
struct inst_tuple {
	uint32_t disk;
	uint64_t start;
	uint64_t sectors;
	char partuuid[INST_GUID_MAX];
};

/* A free range of a disk, on the 1 MiB grid. */
struct inst_room {
	uint64_t start;
	uint64_t sectors;
};

/*
 * The helper's processes: one that answers a request and ends (a probe,
 * the releases, a download), and the session that lives from the first
 * write until the installer ends it (its input open until then), bound
 * to a disk.  One request is answered at a time; the line being read, and
 * whether the rest of a line too long is dropped.
 */
struct inst_helper {
	struct kl_process *once;
	struct kl_process *session;
	int session_open;
	uint32_t session_disk;
	enum inst_job job;
	char line[INST_LINE_MAX];
	int line_long;
};

/* The place of a control the log names for the tests, as the last frame drew it. */
struct inst_logged {
	char name[32];
	struct kl_rect rect;
	int enabled;
};

/* The most controls one frame logs. */
#define INST_LOGGED_MAX		96U

/*
 * The installer: its window and what it draws with, the helper and what
 * it told, the catalog, every choice of the screens, and the progress and
 * the end of an installation.  One lives for the program's run.
 */
struct inst_app {
	/* The application, its window, its input, the desktop's settings and system. */
	struct kl_app *app;
	struct kl_window *window;
	struct kl_ui *ui;
	struct kl_settings *language;
	struct kl_system *system;

	/* The frame and what it is drawn with. */
	uint32_t *pixels;
	uint32_t width;
	uint32_t height;
	uint32_t logical_width;
	uint32_t logical_height;
	unsigned scale;
	struct kl_canvas canvas;
	int canvas_made;
	struct kl_text text;
	struct kl_style style;
	char os_name[INST_NAME_MAX];

	/* A frame is due, something moves, the window changed size, closed or was asked to quit. */
	int dirty;
	int moving;
	int busy;
	int resized;
	int closed;
	int quit;

	/* The main-button presses held (a drag draws every motion), and the whole seconds S9's clock showed. */
	unsigned buttons_held;
	uint64_t clock_second;

	/* The frames shown, and those and the time when the log last told how many. */
	uint64_t frames;
	uint64_t frames_logged;
	uint64_t frames_logged_us;

	/* The screen shown, the dialog over it, and the scroll of its content. */
	enum inst_screen screen;
	enum inst_dialog dialog;
	struct kl_scroll scroll;
	struct kl_rect content;
	int content_height;

	/* The helper, the probe it gave last, and the probe's state (0 none, 1 asked, 2 read, 3 failed). */
	struct inst_helper helper;
	struct inst_probe probe;
	struct inst_probe incoming;
	int probe_state;
	char probe_message[INST_MESSAGE_MAX];

	/*
	 * S1a: the releases offered and their state (0 none, 1 asked, 2 read,
	 * 3 failed), the one chosen (-1 none); the download's state (the same
	 * words), the tag it is of, its step, its bytes and what went wrong.
	 */
	struct inst_release release[INST_RELEASES_MAX];
	unsigned release_count;
	int releases_state;
	int release_chosen;
	char releases_message[INST_MESSAGE_MAX];
	int download_state;
	char download_tag[INST_TAG_MAX];
	char download_step[16];
	uint64_t download_done;
	uint64_t download_total;
	char download_message[INST_MESSAGE_MAX];

	/* The catalog, read from the downloaded system. */
	struct inst_catalog catalog;

	/* S2: the disk chosen (its registration number, 0 for none). */
	uint32_t disk;

	/* S3: the whole disk (1), a free space (0), or nothing yet (-1). */
	int whole;

	/*
	 * S4, the free space: the partition selected, the partitions marked for
	 * deletion (nothing is written before S8), the first sector of the free
	 * range chosen and whether one is, and the size asked of it, as text.
	 */
	struct inst_tuple selected;
	int has_selected;
	struct inst_tuple removed[INST_REMOVED_MAX];
	unsigned removed_count;
	uint64_t room_start;
	int has_room;
	struct kl_field room_size;

	/* S7: the firmware's licences agreed, the other packages shown, and the licence viewer. */
	int license_agreed;
	int other_open;
	int license_view;
	unsigned license_index;
	char *license_text;
	size_t license_length;
	size_t license_offset;
	size_t license_page_end;
	size_t license_history[64];
	unsigned license_depth;
	int pending_item;

	/*
	 * S7: the default packages the helper installs after the units (its
	 * settings name them; empty when there are none to offer), and whether
	 * the person keeps them.
	 */
	char packages[INST_PACKAGES_MAX];
	int packages_chosen;

	/* S7a: the user, the automatic login and the hostname; S7c: the password; S7b: the PIN, typed twice. */
	struct kl_field user;
	struct kl_field fullname;
	struct kl_field password;
	struct kl_field password_again;
	struct kl_field pin;
	struct kl_field pin_again;
	struct kl_field hostname;
	int autologin;

	/* S7b: the second typing of the PIN, what the page says, and the field to be given the keyboard. */
	int pin_second;
	enum inst_pin_note pin_note;
	int pin_focus;

	/*
	 * A Secure PIN: whether the PIN chosen on S7b is one (the disk and the
	 * computer allow it), whether S7c goes without a password (only then),
	 * passkey's word when it made no line, the line it made and the
	 * recovery code S7d shows.  The last two are secrets, forgotten with
	 * the PIN and once the installation is sent.
	 */
	int secure;
	int no_password;
	char pin_word[INST_WORD_MAX];
	char secure_pin[INST_SECURE_LINE_SIZE];
	char recovery[PASSKEY_RECOVERY_SIZE];

	/* S8: the erasure of the whole disk, or of the partitions deleted, agreed. */
	int erase_agreed;

	/* S9: the step, the bytes unpacked, the unit, when it started, and the cancellation asked. */
	unsigned step;
	unsigned steps;
	char step_name[32];
	uint64_t bytes_done;
	uint64_t bytes_total;
	char unit_name[INST_NAME_MAX];
	uint64_t started_us;
	uint64_t ended_us;
	int stop_asked;

	/*
	 * S10 and S11: what was written, the failure, the helper's states, the
	 * loader's place and the firmware's boot entry ("none" when none was
	 * made).
	 */
	char writes[INST_WRITES_MAX][INST_MESSAGE_MAX];
	unsigned write_count;
	int canceled;
	int disk_unchanged;
	int may_have_written;
	char fail_step[32];
	int fail_errno;
	char fail_text[INST_MESSAGE_MAX];
	char states[INST_STATES_MAX][INST_MESSAGE_MAX];
	unsigned state_count;
	char loader_path[INST_PATH_MAX];
	char boot_entry[8];
	char installed_user[INST_NAME_MAX];
	char power_message[INST_MESSAGE_MAX];

	/* The controls the log named last, and those of the frame being drawn. */
	struct inst_logged logged[INST_LOGGED_MAX];
	unsigned logged_count;
	struct inst_logged drawn[INST_LOGGED_MAX];
	unsigned drawn_count;
	enum inst_screen logged_screen;
	enum inst_dialog logged_dialog;
	int logged_once;
};

/* main.c */
void inst_log(const char *format, ...);
void inst_control(struct inst_app *app, const char *name, const struct kl_rect *rect, int enabled);
void inst_redraw(struct inst_app *app);

/* helper.c */
int inst_helper_probe(struct inst_app *app);
int inst_helper_releases(struct inst_app *app);
int inst_helper_download(struct inst_app *app, const char *tag);
void inst_helper_stop(struct inst_app *app);
int inst_helper_request(struct inst_app *app, uint32_t disk, enum inst_job job, const char *request);
int inst_helper_passkey(struct inst_app *app, const char *request);	/* runs passkey with one request; EBUSY while another is answered */
void inst_helper_end_session(struct inst_app *app);
void inst_helper_ready(struct inst_app *app, struct kl_process *process, unsigned ready);
int inst_helper_busy(const struct inst_app *app);

/* catalog.c */
int inst_catalog_read(struct inst_catalog *catalog);
void inst_catalog_choose(struct inst_catalog *catalog);
int inst_item_by_dependency(const struct inst_catalog *catalog, unsigned item);
int inst_item_find(const struct inst_catalog *catalog, const char *id);
int inst_catalog_unit_find(const struct inst_catalog *catalog, const char *name);
int inst_catalog_has(const struct inst_catalog *catalog, const char *unit);
int inst_license_load(struct inst_app *app, unsigned index);
void inst_license_close(struct inst_app *app);

/* packages.c */
void inst_packages_read(struct inst_app *app);

/* disk.c */
int inst_probe_line(struct inst_probe *probe, char *line);
const struct inst_disk *inst_disk_find(const struct inst_probe *probe, uint32_t registration);
const struct inst_part *inst_part_find(const struct inst_probe *probe, const struct inst_tuple *tuple);
void inst_tuple_of(const struct inst_part *part, struct inst_tuple *tuple);
int inst_tuple_same(const struct inst_tuple *left, const struct inst_tuple *right);
const char *inst_disk_refusal(const struct inst_app *app, const struct inst_disk *disk);
const char *inst_whole_refusal(const struct inst_app *app, const struct inst_disk *disk);
const char *inst_free_refusal(const struct inst_app *app, const struct inst_disk *disk);
int inst_disk_damaged(const struct inst_disk *disk);
int inst_part_removed(const struct inst_app *app, const struct inst_part *part);
unsigned inst_rooms(const struct inst_app *app, const struct inst_disk *disk, struct inst_room *room, unsigned most);
int inst_room_chosen(const struct inst_app *app, const struct inst_disk *disk, struct inst_room *room);
uint64_t inst_free_least_bytes(const struct inst_app *app);
int inst_part_esp(const struct inst_part *part);
unsigned inst_removed_on(const struct inst_app *app, const struct inst_disk *disk);
int inst_other_install(const struct inst_app *app, const struct inst_disk *disk);
void inst_part_line(const struct inst_disk *disk, const struct inst_part *part, char *text, size_t size);
const char *inst_type_name(const char *type);
void inst_bytes_text(uint64_t bytes, char *text, size_t size);
uint64_t inst_part_bytes(const struct inst_disk *disk, const struct inst_part *part);
uint64_t inst_disk_bytes(const struct inst_disk *disk);
uint64_t inst_whole_swap_bytes(const struct inst_app *app, const struct inst_disk *disk);
uint64_t inst_root_needed(const struct inst_app *app, int base_only);
int inst_size_parse(const char *text, uint64_t *bytes);

/* flow.c */
void inst_flow_start(struct inst_app *app);
void inst_flow_line(struct inst_app *app, enum inst_job job, char *line);
void inst_flow_ended(struct inst_app *app, enum inst_job job, int status);
const char *inst_next_refusal(struct inst_app *app);
void inst_next(struct inst_app *app);
void inst_back(struct inst_app *app);
void inst_show(struct inst_app *app, enum inst_screen screen);
void inst_cancel_asked(struct inst_app *app);
void inst_dialog_answer(struct inst_app *app, int answer);
int inst_free_size(struct inst_app *app, uint64_t *bytes, const char **reason);	/* 1 with the size, or 0 with why not */
void inst_room_choose(struct inst_app *app, const struct inst_room *room);
void inst_room_use(struct inst_app *app, int half);
void inst_part_mark(struct inst_app *app, int removed);	/* marks or unmarks the partition selected */
void inst_disk_choose(struct inst_app *app, uint32_t registration);
void inst_way_choose(struct inst_app *app, int whole);	/* S3: 1 the whole disk, 0 a free space */
void inst_item_toggle(struct inst_app *app, unsigned item);
void inst_start_over(struct inst_app *app);
void inst_probe_again(struct inst_app *app);
void inst_releases_again(struct inst_app *app);
void inst_release_choose(struct inst_app *app, unsigned release);
void inst_reboot(struct inst_app *app);
const char *inst_screen_word(enum inst_screen screen);
int inst_user_refusal(const struct inst_app *app, const char **reason);
void inst_pin_submit(struct inst_app *app);	/* ends a typing of S7b: the second one, or the page after */
void inst_pin_plain(struct inst_app *app);	/* "Use a PIN Instead" of a Secure PIN */

/* screens.c */
void inst_draw(struct inst_app *app, uint64_t now_us);

#endif
