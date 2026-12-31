/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The wizard's flow: which screen follows which, what each screen needs
 * before Next is offered (and the one line that says why not), the
 * dialogs that confirm what cannot be undone, and the requests to the
 * helper with what their answers change.  S4 only marks partitions for
 * deletion and chooses a free space: nothing is written before S8, whose
 * one install request writes it all.  The helper's lines arrive here
 * (inst_flow_line) with the request they answer.
 *
 * When the computer has a security chip and the disk stays in it, S7b
 * chooses a Secure PIN: the running system's passkey makes its line, and
 * S7c may then go without a password, S7d showing a recovery code.
 */

#include "installer.h"

#include "include/kern/os-name.h"
#include "userland/base/passkey/passkey.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The longest login name, display name, password, PIN and hostname (admin/plan.h). */
#define FLOW_USER_MAX		32U
#define FLOW_FULLNAME_MAX	64U
#define FLOW_PASSWORD_MAX	256U
#define FLOW_PIN_MAX		6U
#define FLOW_HOSTNAME_MAX	63U

/* The uid of the image's default user, whom the installation's user replaces. */
#define FLOW_DEFAULT_UID	1000L

/* The words of the screens, for the log and the tests. */
static const char *const flow_screen_words[INST_SCREENS] = {
	"s1-welcome", "s1a-release", "s2-disk", "s3-handling", "s4-free", "s7-items", "s7a-user", "s7b-pin", "s7c-password",
	"s7d-code", "s8-confirm", "s9-progress", "s10-failed", "s11-done"
};

static void flow_probe(struct inst_app *app);
static void flow_releases(struct inst_app *app);
static void flow_releases_line(struct inst_app *app, char *line);
static void flow_download(struct inst_app *app);
static void flow_download_line(struct inst_app *app, char *line);
static void flow_download_ended(struct inst_app *app);
static const char *flow_download_reason(int error);
static void flow_probe_line(struct inst_app *app, char *line);
static void flow_probe_read(struct inst_app *app);
static void flow_install_line(struct inst_app *app, char *line);
static void flow_failed(struct inst_app *app, const char *step, int error, const char *text);
static const struct inst_disk *flow_disk(const struct inst_app *app);
static uint64_t flow_root_bytes(struct inst_app *app);
static int flow_disk_text(const struct inst_app *app, const struct inst_disk *disk, char *text, size_t size);
static void flow_tuple_text(const struct inst_tuple *tuple, char *text, size_t size);
static int flow_field(char *text, size_t size, size_t *used, const char *word, const char *value);
static int flow_append(char *text, size_t size, size_t *used, const char *format, ...);
static void flow_install(struct inst_app *app);
static int flow_free_layout(struct inst_app *app, const struct inst_disk *disk, char *request, size_t *used);
static void flow_record_write(struct inst_app *app, const char *what);
static void flow_record_free(struct inst_app *app);
static void flow_room_default(struct inst_app *app);
static int flow_largest_room(const struct inst_app *app, const struct inst_disk *disk, uint64_t least, struct inst_room *room);
static void flow_size_set(struct inst_app *app, uint64_t bytes);
static void flow_size_tenths(uint64_t tenths, char *text, size_t size);
static void flow_forget_choices(struct inst_app *app);
static void flow_forget_gone(struct inst_app *app, const struct inst_disk *disk);
static void flow_forget_passwords(struct inst_app *app);
static void flow_forget_pin(struct inst_app *app);
static void flow_pin_start(struct inst_app *app, enum inst_pin_note note);
static void flow_secure_decide(struct inst_app *app);
static void flow_secure_make(struct inst_app *app);
static void flow_secure_line(struct inst_app *app, const char *line);
static void flow_secure_failed(struct inst_app *app, const char *word);
static void flow_code_show(struct inst_app *app);
static int flow_password_refusal(const struct inst_app *app, const char **reason);
static int flow_name_valid(const char *name);
static int flow_text_valid(const char *text, size_t most, int colon);
static int flow_hostname_valid(const char *name);
static int flow_system_user(const struct inst_app *app, const char *name);

/*
 * The reason that names the smallest size of a free space: inst_free_size
 * writes it, and it holds until the next call.
 */
static char flow_least_reason[INST_MESSAGE_MAX];

/*
 * Starts the wizard: the system's name, the fields' first values and the
 * first probe, on S1 (the releases are asked for once the disks are read).
 */
void
inst_flow_start(
	struct inst_app *app)
{
	/* No release yet: the catalog comes with the system's download. */
	app->release_chosen = -1;

	/* Sets the fallback system name until the probe reports one. */
	(void)snprintf(app->os_name, sizeof(app->os_name), "%s", ZEDBSD_OS_NAME);

	/* The choices at their start. */
	app->whole = -1;
	app->autologin = 1;
	kl_field_set(&app->hostname, "zedbsd");
	kl_field_set_limit(&app->user, FLOW_USER_MAX);
	kl_field_set_limit(&app->fullname, FLOW_FULLNAME_MAX);
	kl_field_set_limit(&app->hostname, FLOW_HOSTNAME_MAX);
	app->password.secret = 1;
	app->password_again.secret = 1;
	flow_forget_pin(app);

	/* The first screen, and the disks asked for. */
	inst_show(app, INST_S1);
	flow_probe(app);
}

/* Takes a line of the helper's answer to a request. */
void
inst_flow_line(
	struct inst_app *app,
	enum inst_job job,
	char *line)
{
	/* By the request it answers. */
	switch (job) {
	case INST_JOB_PROBE:
		flow_probe_line(app, line);
		break;
	case INST_JOB_INSTALL:
		flow_install_line(app, line);
		break;
	case INST_JOB_RELEASES:
		flow_releases_line(app, line);
		break;
	case INST_JOB_DOWNLOAD:
		flow_download_line(app, line);
		break;
	case INST_JOB_SECURE_PIN:
		flow_secure_line(app, line);
		break;
	default:
		break;
	}

	/* The screen is drawn again for what the line changed. */
	app->dirty = 1;
}

/*
 * Takes the end of a request (status 0 when it ended by its own line,
 * else the helper's end): a probe that never ended failed, and an
 * installation that never ended failed.
 */
void
inst_flow_ended(
	struct inst_app *app,
	enum inst_job job,
	int status)
{
	/* By the request that ended. */
	app->dirty = 1;
	if (job == INST_JOB_PROBE) {
		if (app->probe_state == 1) {
			app->probe_state = 3;
			if (app->probe_message[0] == '\0')
				(void)snprintf(app->probe_message, sizeof(app->probe_message), "%s (%d)", kl_tr("The installer's helper did not answer."), status);
		}

		/* The probe is over; the releases are asked for after the first one. */
		inst_log("PROBE state=%d disks=%u", app->probe_state, app->probe.disk_count);
		if (app->releases_state == 0)
			flow_releases(app);
		return;
	}

	/* The list of the releases: one that never ended failed. */
	if (job == INST_JOB_RELEASES) {
		if (app->releases_state == 1) {
			app->releases_state = 3;
			if (app->releases_message[0] == '\0')
				(void)snprintf(app->releases_message, sizeof(app->releases_message), "%s", kl_tr("The installer's helper did not answer."));
		}

		/* The list is over. */
		inst_log("RELEASES state=%d count=%u", app->releases_state, app->release_count);
		return;
	}

	/* passkey ended without an answer while S7b still waits for one. */
	if (job == INST_JOB_SECURE_PIN) {
		if (app->screen == INST_S7B && app->pin_note == INST_PIN_MAKING)
			flow_secure_failed(app, "internal");
		return;
	}

	/* The download: its catalog read, or its failure. */
	if (job == INST_JOB_DOWNLOAD) {
		flow_download_ended(app);
		return;
	}

	/* An installation the helper left without an answer. */
	if (job == INST_JOB_INSTALL && app->screen == INST_S9)
		flow_failed(app, "helper", EIO, kl_tr("The installer's helper ended."));
}

/*
 * Reports why Next is not offered on the screen shown (one line), or NULL
 * when it is.
 */
const char *
inst_next_refusal(
	struct inst_app *app)
{
	const struct inst_disk *disk;
	const char *reason;
	uint64_t needed;
	uint64_t bytes;
	unsigned removed;
	int refused;
	int firmware;
	int sized;

	/* The helper's answer comes first. */
	disk = flow_disk(app);
	switch (app->screen) {
	case INST_S1:
		if (app->probe_state == 1 || app->probe_state == 0)
			return kl_tr("Looking at the disks...");
		if (app->probe_state == 3)
			return kl_tr("The disks could not be read.");
		if (!app->probe.uefi)
			return kl_tr("The installer works only on a computer started with UEFI.");
		return NULL;
	case INST_S1A:
		if (app->releases_state == 0 || app->releases_state == 1)
			return kl_tr("Looking for the releases...");
		if (app->releases_state == 3)
			return kl_tr("The releases could not be read.");
		if (app->release_count == 0U)
			return kl_tr("No release can be installed.");
		if (app->release_chosen < 0)
			return kl_tr("Choose a release.");
		if (app->download_state == 1)
			return kl_tr("Downloading the system...");
		return NULL;
	case INST_S2:
		if (disk == NULL)
			return kl_tr("Choose a disk.");
		reason = inst_disk_refusal(app, disk);
		if (reason != NULL)
			return kl_tr(reason);
		if (app->probe_state == 1)
			return kl_tr("Looking at the disks...");
		return NULL;
	case INST_S3:
		if (disk == NULL)
			return kl_tr("The disk is gone.");
		if (app->whole < 0)
			return kl_tr("Choose how to use the disk.");

		/* The way chosen must be open on this disk. */
		if (app->whole == 1)
			reason = inst_whole_refusal(app, disk);
		else
			reason = inst_free_refusal(app, disk);

		/* A way that is closed says why. */
		if (reason != NULL)
			return kl_tr(reason);

		/* The way chosen is open. */
		return NULL;
	case INST_S4:
		sized = inst_free_size(app, &bytes, &reason);
		if (!sized)
			return reason;

		/* The size holds. */
		return NULL;
	case INST_S7:
		needed = inst_root_needed(app, 0);
		bytes = flow_root_bytes(app);
		if (bytes < needed)
			return kl_tr("The system's partition is too small for what is chosen.");
		firmware = inst_catalog_has(&app->catalog, "firmware");
		if (firmware && app->catalog.license_count > 0U && !app->license_agreed)
			return kl_tr("Agree to the firmware's licences, or leave the firmware out.");
		return NULL;
	case INST_S7A:
		refused = inst_user_refusal(app, &reason);
		if (refused)
			return reason;
		return NULL;
	case INST_S7B:
		/* The keys end a typing of the PIN; Next stays faded, with no words. */
		return "";
	case INST_S7C:
		refused = flow_password_refusal(app, &reason);
		if (refused)
			return reason;
		return NULL;
	case INST_S7D:
		/* The code is there to be written down; "I Wrote It Down" goes on. */
		return NULL;
	case INST_S8:
		if (app->whole == 1 && !app->erase_agreed)
			return kl_tr("Agree that everything on the disk is erased.");

		/* A free space: its size still holds, and each partition deleted was agreed. */
		if (app->whole == 0) {
			sized = inst_free_size(app, &bytes, &reason);
			if (!sized)
				return reason;

			/* How many partitions the person has to agree to delete. */
			removed = inst_removed_on(app, disk);
			if (removed > 0U && !app->erase_agreed)
				return kl_tr("Agree that the partitions listed are deleted.");
		}

		/* No helper may be running. */
		refused = inst_helper_busy(app);
		if (refused)
			return kl_tr("Waiting for the installer's helper...");
		return NULL;
	default:
		break;
	}

	/* The last screens have no Next. */
	return "";
}

/* Goes to the screen after the one shown, when its checks allow (some through a dialog). */
void
inst_next(
	struct inst_app *app)
{
	const struct inst_disk *disk;
	const char *reason;
	int same;

	/* Only when the screen is ready. */
	reason = inst_next_refusal(app);
	if (reason != NULL)
		return;

	/* The screen that follows. */
	disk = flow_disk(app);
	switch (app->screen) {
	case INST_S1:
		inst_show(app, INST_S1A);
		if (app->releases_state == 0 || app->releases_state == 3)
			flow_releases(app);
		break;
	case INST_S1A:
		/* The system of the release chosen, downloaded and read, or its download now. */
		same = strcmp(app->download_tag, app->release[app->release_chosen].tag);
		if (app->download_state == 2 && same == 0 && app->catalog.read) {
			inst_show(app, INST_S2);
			break;
		}
		flow_download(app);
		break;
	case INST_S2:
		/* A session bound to another disk ends. */
		if (app->helper.session != NULL && disk != NULL && app->helper.session_disk != disk->registration)
			inst_helper_end_session(app);
		inst_show(app, INST_S3);
		break;
	case INST_S3:
		if (app->whole == 1) {
			inst_show(app, INST_S7);
			break;
		}

		/* S4 opens with a free space chosen, when one is large enough. */
		inst_show(app, INST_S4);
		flow_room_default(app);
		break;
	case INST_S4:
		inst_show(app, INST_S7);
		break;
	case INST_S7:
		inst_show(app, INST_S7A);
		break;
	case INST_S7A:
		flow_secure_decide(app);
		flow_pin_start(app, INST_PIN_QUIET);
		inst_show(app, INST_S7B);
		break;
	case INST_S7C:
		/* Without a password the recovery code comes first. */
		if (app->no_password) {
			flow_code_show(app);
			break;
		}
		inst_show(app, INST_S8);
		break;
	case INST_S7D:
		inst_show(app, INST_S8);
		break;
	case INST_S8:
		app->dialog = INST_DIALOG_START;
		break;
	default:
		break;
	}

	/* The screen is drawn again for the one now shown. */
	app->dirty = 1;
}

/* Goes to the screen before the one shown. */
void
inst_back(
	struct inst_app *app)
{
	/* The screen that comes before. */
	switch (app->screen) {
	case INST_S1A:
		/* A list or a download that runs stops. */
		inst_helper_stop(app);
		inst_show(app, INST_S1);
		break;
	case INST_S2:
		inst_show(app, INST_S1A);
		break;
	case INST_S3:
		inst_show(app, INST_S2);
		break;
	case INST_S4:
		inst_show(app, INST_S3);
		break;
	case INST_S7:
		if (app->whole == 1)
			inst_show(app, INST_S3);
		else
			inst_show(app, INST_S4);

		break;
	case INST_S7A:
		inst_show(app, INST_S7);
		break;
	case INST_S7B:
		/* Not while the security chip works on the line. */
		if (app->pin_note == INST_PIN_MAKING)
			break;

		/* From the second typing to the first; from the first to the user. */
		if (app->pin_second) {
			flow_pin_start(app, INST_PIN_QUIET);
			app->dirty = 1;
			break;
		}
		inst_show(app, INST_S7A);
		break;
	case INST_S7C:
		flow_pin_start(app, INST_PIN_QUIET);
		inst_show(app, INST_S7B);
		break;
	case INST_S7D:
		inst_show(app, INST_S7C);
		break;
	case INST_S8:
		if (app->no_password)
			inst_show(app, INST_S7D);
		else
			inst_show(app, INST_S7C);
		break;
	default:
		break;
	}
}

/* Shows a screen from its top (logged). */
void
inst_show(
	struct inst_app *app,
	enum inst_screen screen)
{
	/* The screen, its dialog gone, its content from the top. */
	app->screen = screen;
	app->dialog = INST_DIALOG_NONE;
	app->license_view = 0;
	kl_scroll_move_to(&app->scroll, 0.0, 0.0, 0, kl_clock_us());
	kl_ui_clear_focus(app->ui);
	app->dirty = 1;
	inst_log("SCREEN name=%s", flow_screen_words[screen]);
}

/* Asks to cancel: the screens' Cancel, confirmed by a dialog (S9's stops the installation). */
void
inst_cancel_asked(
	struct inst_app *app)
{
	/* The last screens have nothing to cancel. */
	if (app->screen == INST_S10 || app->screen == INST_S11)
		return;

	/* S9 stops the installation; the others go to S10. */
	if (app->screen == INST_S9) {
		if (!app->stop_asked)
			app->dialog = INST_DIALOG_STOP;
		app->dirty = 1;
		return;
	}

	/* Asks to leave the wizard. */
	app->dialog = INST_DIALOG_CANCEL;
	app->dirty = 1;
}

/* Takes a dialog's answer: 0 the main button, any other the last (cancel). */
void
inst_dialog_answer(
	struct inst_app *app,
	int answer)
{
	enum inst_dialog dialog;
	int item;

	/* The dialog goes either way. */
	dialog = app->dialog;
	app->dialog = INST_DIALOG_NONE;
	app->dirty = 1;
	inst_log("DIALOG answer=%d dialog=%d", answer, (int)dialog);
	if (answer != 0)
		return;

	/* What the main button does. */
	switch (dialog) {
	case INST_DIALOG_CANCEL:
		app->canceled = 1;
		(void)snprintf(app->fail_step, sizeof(app->fail_step), "%s", "");
		app->fail_text[0] = '\0';
		inst_show(app, INST_S10);
		break;
	case INST_DIALOG_DELETE:
		inst_part_mark(app, 1);
		break;
	case INST_DIALOG_DROP_DESKTOP:
	case INST_DIALOG_DROP_FIRMWARE:
		item = app->pending_item;
		if (item >= 0 && (unsigned)item < app->catalog.item_count) {
			app->catalog.item[item].chosen = 0;
			inst_catalog_choose(&app->catalog);
		}

		break;
	case INST_DIALOG_START:
		flow_install(app);
		break;
	case INST_DIALOG_STOP:
		app->stop_asked = 1;
		(void)inst_helper_request(app, app->disk, INST_JOB_CANCEL, "cancel\n");
		inst_log("INSTALL cancel-asked");
		break;
	default:
		break;
	}
}

/*
 * Gives the size of the installation into the free space chosen, in whole
 * MiB: returns 1 with it, or 0 with why it cannot be, in S4's order of the
 * reasons.  S4, S7, S8 and the request all take the size from here.
 */
int
inst_free_size(
	struct inst_app *app,
	uint64_t *bytes,
	const char **reason)
{
	const struct inst_disk *disk;
	struct inst_room room;
	const char *refusal;
	char least_text[32];
	uint64_t room_bytes;
	uint64_t least;
	uint64_t size;
	unsigned removed;
	unsigned kept;
	int chosen;
	int error;

	/* The disk. */
	*bytes = 0;
	*reason = NULL;
	disk = flow_disk(app);
	if (disk == NULL) {
		*reason = kl_tr("The disk is gone.");
		return 0;
	}

	/* The table still allows a free space: a list read again may have found it damaged, with no partition left to see. */
	refusal = inst_free_refusal(app, disk);
	if (refusal != NULL) {
		*reason = kl_tr(refusal);
		return 0;
	}

	/* The entries that stay leave room for the three new ones. */
	removed = inst_removed_on(app, disk);
	kept = 0U;
	if (disk->entries > removed)
		kept = disk->entries - removed;

	/* A table without three free entries cannot take the layout. */
	if (kept + INST_NEW_PARTS > INST_ENTRIES_MAX) {
		*reason = kl_tr("The disk's partition table has no room for three more partitions. Delete a partition.");
		return 0;
	}

	/* A free space chosen. */
	chosen = inst_room_chosen(app, disk, &room);
	if (!chosen) {
		*reason = kl_tr("Choose a free space.");
		return 0;
	}

	/* The size typed. */
	error = inst_size_parse(app->room_size.text, &size);
	if (error != 0) {
		*reason = kl_tr("Enter a size, such as 100 GiB.");
		return 0;
	}

	/* It must fit in the free space. */
	room_bytes = room.sectors * disk->sector_bytes;
	if (size > room_bytes) {
		*reason = kl_tr("The size does not fit in the free space chosen.");
		return 0;
	}

	/* It must hold the three partitions; the smallest is told in whole GiB, rounded up. */
	least = inst_free_least_bytes(app);
	if (size < least) {
		(void)snprintf(least_text, sizeof(least_text), "%llu GiB", (unsigned long long)((least + INST_GIB - 1U) / INST_GIB));
		(void)kl_tr_format(flow_least_reason, sizeof(flow_least_reason), kl_tr("At least {1} is needed. Choose a larger size, or delete a partition."),
				   least_text, (const char *)NULL);
		*reason = flow_least_reason;
		return 0;
	}

	/* Succeeded: the size may be installed. */
	*bytes = size;
	return 1;
}

/* Chooses a free space on S4, its whole size asked; a partition selected is no longer. */
void
inst_room_choose(
	struct inst_app *app,
	const struct inst_room *room)
{
	const struct inst_disk *disk;

	/* The disk the free space is on. */
	disk = flow_disk(app);
	if (disk == NULL)
		return;

	/* The one thing selected is now this free space. */
	app->room_start = room->start;
	app->has_room = 1;
	app->has_selected = 0;
	flow_size_set(app, room->sectors * disk->sector_bytes);
	app->dirty = 1;
	inst_log("ROOM chosen start=%llu sectors=%llu", (unsigned long long)room->start, (unsigned long long)room->sectors);
}

/*
 * Puts the size of the free space chosen in the field: all of it, or half
 * of it in whole MiB (not less than the smallest installation).
 */
void
inst_room_use(
	struct inst_app *app,
	int half)
{
	const struct inst_disk *disk;
	struct inst_room room;
	uint64_t bytes;
	uint64_t least;
	int chosen;

	/* The free space chosen. */
	disk = flow_disk(app);
	if (disk == NULL)
		return;

	/* The free space chosen. */
	chosen = inst_room_chosen(app, disk, &room);
	if (!chosen)
		return;

	/* Half of it, but not below the smallest size. */
	bytes = room.sectors * disk->sector_bytes;
	if (half) {
		bytes = bytes / 2U / INST_MIB * INST_MIB;
		least = inst_free_least_bytes(app);
		if (bytes < least)
			bytes = least;
	}

	/* The field holds it from now. */
	flow_size_set(app, bytes);
	app->dirty = 1;
	inst_log("ROOM size half=%d bytes=%llu", half, (unsigned long long)bytes);
}

/*
 * Marks the partition selected for deletion, or takes its mark off; no
 * disk is written.  The free space is chosen again: where the partition
 * marked was, or where the chosen one began, or else the largest.
 */
void
inst_part_mark(
	struct inst_app *app,
	int removed)
{
	const struct inst_disk *disk;
	const struct inst_part *part;
	struct inst_room room[INST_ROOMS_MAX];
	unsigned count;
	unsigned index;
	unsigned found;
	unsigned i;
	int marked;
	int same;

	/* The partition selected, still on the disk. */
	disk = flow_disk(app);
	if (disk == NULL || !app->has_selected)
		return;

	/* The probe's record of it. */
	part = inst_part_find(&app->probe, &app->selected);
	if (part == NULL)
		return;

	/* The mark put or taken off. */
	marked = inst_part_removed(app, part);
	if (removed && !marked) {
		if (app->removed_count >= INST_REMOVED_MAX)
			return;

		/* The mark, at the end of the list. */
		app->removed[app->removed_count] = app->selected;
		app->removed_count++;
	} else if (!removed && marked) {
		for (i = 0; i < app->removed_count; i++) {
			same = inst_tuple_same(&app->removed[i], &app->selected);
			if (same)
				break;
		}

		/* The last mark fills the place left. */
		app->removed_count--;
		app->removed[i] = app->removed[app->removed_count];
	} else {
		return;
	}

	/* What is deleted changed, so the agreement to it is asked again. */
	app->erase_agreed = 0;
	app->dirty = 1;
	inst_log("PART mark slot=%u removed=%d", part->slot, removed);

	/* The free space where the partition marked was, or where the chosen one began. */
	count = inst_rooms(app, disk, room, INST_ROOMS_MAX);
	found = count;
	for (i = 0; i < count && found == count; i++) {
		if (removed) {
			if (part->start < room[i].start + room[i].sectors && room[i].start < part->start + part->sectors)
				found = i;
		} else if (app->room_start >= room[i].start && app->room_start - room[i].start < room[i].sectors) {
			found = i;
		}
	}

	/* A disk with no free space has nothing to choose. */
	if (count == 0U) {
		app->has_room = 0;
		return;
	}

	/* Else the largest one. */
	index = found;
	if (found == count) {
		index = 0U;
		for (i = 1; i < count; i++) {
			if (room[i].sectors > room[index].sectors)
				index = i;
		}
	}

	/* Chooses it. */
	inst_room_choose(app, &room[index]);
}

/* Chooses a disk on S2; another one forgets what was chosen for the one before. */
void
inst_disk_choose(
	struct inst_app *app,
	uint32_t registration)
{
	/* The same disk keeps its choices. */
	if (app->disk == registration)
		return;

	/* Another disk starts without them. */
	flow_forget_choices(app);
	app->disk = registration;
	app->dirty = 1;
}

/*
 * Chooses S3's way of using the disk.  What was agreed to on S8 was of the
 * other way; S4's marks stay.
 */
void
inst_way_choose(
	struct inst_app *app,
	int whole)
{
	/* The same way keeps what was agreed. */
	if (app->whole == whole)
		return;

	/* Another way. */
	app->erase_agreed = 0;
	app->whole = whole;
	app->dirty = 1;
}

/*
 * Turns an item of S7 on or off: the required base stays, a heading opens
 * or closes, the desktop and the firmware go only after a warning, an
 * item that comes with another stays.
 */
void
inst_item_toggle(
	struct inst_app *app,
	unsigned item)
{
	struct inst_item *entry;
	int same;
	int needed;

	/* An item there is. */
	if (item >= app->catalog.item_count)
		return;
	entry = &app->catalog.item[item];
	app->dirty = 1;

	/* A heading: "Other packages" opens and closes. */
	if (entry->unit_count == 0U) {
		same = strcmp(entry->id, "other");
		if (same == 0)
			app->other_open = !app->other_open;
		return;
	}

	/* The base, and an item another needs, stay. */
	if (entry->fallback == 2)
		return;
	needed = inst_item_by_dependency(&app->catalog, item);
	if (needed)
		return;

	/* The desktop and the firmware go after a warning. */
	if (entry->chosen) {
		same = strcmp(entry->id, "desktop");
		if (same == 0) {
			app->pending_item = (int)item;
			app->dialog = INST_DIALOG_DROP_DESKTOP;
			return;
		}

		/* The firmware too. */
		same = strcmp(entry->id, "firmware");
		if (same == 0) {
			app->pending_item = (int)item;
			app->dialog = INST_DIALOG_DROP_FIRMWARE;
			return;
		}
	}

	/* Any other turns over. */
	entry->chosen = !entry->chosen;
	inst_catalog_choose(&app->catalog);
}

/*
 * Starts again from S2 (S10's "Start over"): the choices go, the disks
 * are read again; the session, if one runs, stays bound to its disk.
 */
void
inst_start_over(
	struct inst_app *app)
{
	/* The choices of the screens and of the last attempt. */
	app->disk = 0;
	app->whole = -1;
	app->secure = 0;
	flow_forget_choices(app);
	app->write_count = 0;
	app->state_count = 0;
	app->canceled = 0;
	app->disk_unchanged = 0;
	app->fail_step[0] = '\0';
	app->fail_text[0] = '\0';
	app->stop_asked = 0;
	app->step = 0;
	app->bytes_done = 0;
	app->bytes_total = 0;

	/* S2, the disks read again. */
	inst_show(app, INST_S2);
	flow_probe(app);
}

/* Asks for the disks again (S1's Try again, S2's Reload), the choices kept while their disk stays. */
void
inst_probe_again(
	struct inst_app *app)
{
	/* A new list. */
	flow_probe(app);
	app->dirty = 1;
}

/* Asks for the releases again (S1a's Try again). */
void
inst_releases_again(
	struct inst_app *app)
{
	/* A new list. */
	flow_releases(app);
	app->dirty = 1;
}

/*
 * Chooses a release on S1a (not while its system downloads).  Another
 * release than the one downloaded forgets the download and its catalog.
 */
void
inst_release_choose(
	struct inst_app *app,
	unsigned release)
{
	/* Not a release of the list, or a download under way. */
	if (release >= app->release_count || app->download_state == 1)
		return;

	/* The choice. */
	app->release_chosen = (int)release;
	app->download_message[0] = '\0';
	if (app->download_state == 3)
		app->download_state = 0;
	inst_log("RELEASE chosen tag=%s", app->release[release].tag);
	app->dirty = 1;
}

/* Restarts the computer (S11), through the desktop's power rules. */
void
inst_reboot(
	struct inst_app *app)
{
	uint32_t request;
	int error;

	/* The session ends first. */
	inst_helper_end_session(app);

	/* The desktop's system restarts the computer. */
	if (app->system == NULL)
		app->system = kl_app_system(app->app);
	error = ENOTSUP;
	if (app->system != NULL)
		error = kl_system_power_action(app->system, KL_POWER_REBOOT, &request);

	/* A restart that was refused is told on S11. */
	inst_log("REBOOT error=%d", error);
	if (error != 0)
		(void)snprintf(app->power_message, sizeof(app->power_message), "%s (%s)", kl_tr("The computer could not be restarted."), strerror(error));

	/* The screen is drawn again for the message. */
	app->dirty = 1;
}

/* Gives a screen's word for the log. */
const char *
inst_screen_word(
	enum inst_screen screen)
{
	/* The word of a screen there is. */
	if ((unsigned)screen >= INST_SCREENS)
		return "unknown";
	return flow_screen_words[screen];
}

/*
 * Reports whether S7a's answers are refused (1, with the reason) or may
 * be installed (0).
 */
int
inst_user_refusal(
	const struct inst_app *app,
	const char **reason)
{
	int valid;

	/* The login name. */
	valid = flow_name_valid(app->user.text);
	if (!valid) {
		*reason = kl_tr("The user name starts with a small letter; then small letters, digits, - and _.");
		return 1;
	}

	/* A name the system already uses. */
	valid = flow_system_user(app, app->user.text);
	if (valid) {
		*reason = kl_tr("That user name is the system's own.");
		return 1;
	}

	/* The display name. */
	valid = flow_text_valid(app->fullname.text, FLOW_FULLNAME_MAX, 0);
	if (!valid) {
		*reason = kl_tr("The full name cannot hold a colon or control characters.");
		return 1;
	}

	/* The hostname. */
	valid = flow_hostname_valid(app->hostname.text);
	if (!valid) {
		*reason = kl_tr("The computer's name takes small letters, digits and -, up to 63.");
		return 1;
	}

	/* The answers may be installed. */
	*reason = NULL;
	return 0;
}

/*
 * Takes a typing of the PIN on S7b.  The first must be four to six digits
 * and is then typed again; the second must match it, and the password's page
 * follows -- for a Secure PIN once passkey has made its line.  A typing that
 * is refused starts again from the first.
 */
void
inst_pin_submit(
	struct inst_app *app)
{
	int valid;
	int same;

	/* Nothing is taken while the security chip works. */
	if (app->pin_note == INST_PIN_MAKING)
		return;

	/* The first typing: its shape, then the second one asked for. */
	app->dirty = 1;
	if (!app->pin_second) {
		valid = passkey_is_pin(app->pin.text);
		if (!valid) {
			flow_pin_start(app, INST_PIN_SHAPE);
			return;
		}
		app->pin_second = 1;
		app->pin_note = INST_PIN_AGAIN;
		app->pin_focus = 1;
		return;
	}

	/* The second typing: the same digits, or both are chosen again. */
	same = strcmp(app->pin.text, app->pin_again.text);
	if (same != 0) {
		flow_pin_start(app, INST_PIN_DIFFER);
		return;
	}

	/* A Secure PIN is first made into its line. */
	if (app->secure) {
		flow_secure_make(app);
		return;
	}
	app->pin_note = INST_PIN_QUIET;
	inst_show(app, INST_S7C);
}

/* Takes "Use a PIN Instead" on a Secure PIN's page: a PIN without the chip, typed from the first. */
void
inst_pin_plain(
	struct inst_app *app)
{
	/* Only a Secure PIN's page that does not wait for the chip has it. */
	if (app->screen != INST_S7B || app->pin_note == INST_PIN_MAKING)
		return;

	/* No Secure PIN, so a password too; the typings start again. */
	app->secure = 0;
	app->no_password = 0;
	app->pin_word[0] = '\0';
	flow_pin_start(app, INST_PIN_QUIET);
	app->dirty = 1;
	inst_log("PIN plain");
}

/* Reports whether the password typed twice on S7c is refused (1, with the reason) or may be installed (0). */
static int
flow_password_refusal(
	const struct inst_app *app,
	const char **reason)
{
	int same;
	int valid;

	/* A Secure PIN without a password asks for none. */
	if (app->no_password) {
		*reason = NULL;
		return 0;
	}

	/* The user's password, set and typed twice alike. */
	valid = flow_text_valid(app->password.text, FLOW_PASSWORD_MAX, 1);
	if (app->password.length == 0U || !valid) {
		*reason = kl_tr("Type a password for the user.");
		return 1;
	}

	/* The two entries of the user's password. */
	same = strcmp(app->password.text, app->password_again.text);
	if (same != 0) {
		*reason = kl_tr("The user's two passwords differ.");
		return 1;
	}

	/* The password may be installed. */
	*reason = NULL;
	return 0;
}

/* Asks for the disks again, from a new list. */
static void
flow_probe(
	struct inst_app *app)
{
	int error;

	/* A new list, asked. */
	memset(&app->incoming, 0, sizeof(app->incoming));
	app->probe_message[0] = '\0';
	error = inst_helper_probe(app);
	if (error == EBUSY)
		return;
	if (error != 0) {
		app->probe_state = 3;
		(void)snprintf(app->probe_message, sizeof(app->probe_message), "%s (%s)", kl_tr("The installer's helper could not be started."), strerror(error));
		inst_log("PROBE start-failed errno=%d", error);
		return;
	}

	/* The probe is under way. */
	app->probe_state = 1;
}

/* Asks the helper for the releases offered. */
static void
flow_releases(
	struct inst_app *app)
{
	int error;

	/* A new list, asked. */
	error = inst_helper_releases(app);
	if (error == EBUSY)
		return;
	app->release_count = 0;
	app->releases_message[0] = '\0';
	if (error != 0) {
		app->releases_state = 3;
		(void)snprintf(app->releases_message, sizeof(app->releases_message), "%s (%s)", kl_tr("The installer's helper could not be started."), strerror(error));
		inst_log("RELEASES start-failed errno=%d", error);
		return;
	}

	/* The list is under way. */
	app->releases_state = 1;
}

/*
 * Takes a line of the list of the releases: a release, the end (which
 * chooses the newest when none is chosen), or the helper's failure.
 */
static void
flow_releases_line(
	struct inst_app *app,
	char *line)
{
	struct inst_release *release;
	char tag[INST_TAG_MAX];
	char date[INST_DATE_MAX];
	unsigned long long bytes;
	int fields;
	int error;
	int same;

	/* A failure of the helper: why, in the language shown. */
	same = strncmp(line, "FAIL ", 5U);
	if (same == 0) {
		app->releases_state = 3;
		error = 0;
		(void)sscanf(line + 5, "%*s %d", &error);
		(void)snprintf(app->releases_message, sizeof(app->releases_message), "%s", kl_tr(flow_download_reason(error)));
		inst_log("RELEASES failed line=%s", line);
		return;
	}

	/* The end: the newest release is the choice at first. */
	same = strcmp(line, "end");
	if (same == 0) {
		app->releases_state = 2;
		if (app->release_count > 0U && (app->release_chosen < 0 || (unsigned)app->release_chosen >= app->release_count))
			app->release_chosen = 0;
		return;
	}

	/* A release: its tag, its date and its size. */
	same = strncmp(line, "RELEASE ", 8U);
	if (same != 0 || app->release_count == INST_RELEASES_MAX)
		return;
	fields = sscanf(line + 8, "%127s %31s %llu", tag, date, &bytes);
	if (fields != 3)
		return;
	release = &app->release[app->release_count];
	(void)snprintf(release->tag, sizeof(release->tag), "%s", tag);
	(void)snprintf(release->date, sizeof(release->date), "%s", date);
	release->bytes = (uint64_t)bytes;
	app->release_count++;
	inst_log("RELEASE offered tag=%s date=%s bytes=%llu", tag, date, bytes);
}

/* Asks the helper to download the system of the release chosen; the catalog read before goes. */
static void
flow_download(
	struct inst_app *app)
{
	const char *tag;
	int error;

	/* The release chosen. */
	if (app->release_chosen < 0 || (unsigned)app->release_chosen >= app->release_count)
		return;
	tag = app->release[app->release_chosen].tag;

	/* The download, asked. */
	error = inst_helper_download(app, tag);
	if (error == EBUSY)
		return;
	memset(&app->catalog, 0, sizeof(app->catalog));
	(void)snprintf(app->download_tag, sizeof(app->download_tag), "%s", tag);
	app->download_message[0] = '\0';
	app->download_step[0] = '\0';
	app->download_done = 0;
	app->download_total = app->release[app->release_chosen].bytes;
	if (error != 0) {
		app->download_state = 3;
		(void)snprintf(app->download_message, sizeof(app->download_message), "%s (%s)", kl_tr("The installer's helper could not be started."), strerror(error));
		inst_log("DOWNLOAD start-failed errno=%d", error);
		return;
	}

	/* The download is under way. */
	app->download_state = 1;
	inst_log("DOWNLOAD start tag=%s", tag);
}

/* Takes a line of the download: a step, the bytes so far, its end, or its failure. */
static void
flow_download_line(
	struct inst_app *app,
	char *line)
{
	unsigned long long done;
	unsigned long long total;
	char step[16];
	int fields;
	int error;
	int same;

	/* A failure: why, in the language shown. */
	same = strncmp(line, "FAIL ", 5U);
	if (same == 0) {
		app->download_state = 3;
		error = 0;
		(void)sscanf(line + 5, "%*s %d", &error);
		(void)snprintf(app->download_message, sizeof(app->download_message), "%s", kl_tr(flow_download_reason(error)));
		inst_log("DOWNLOAD failed line=%s", line);
		return;
	}

	/* The end: the system is downloaded and checked. */
	same = strcmp(line, "DONE");
	if (same == 0) {
		app->download_state = 2;
		inst_log("DOWNLOAD done tag=%s", app->download_tag);
		return;
	}

	/* A step. */
	same = strncmp(line, "STEP ", 5U);
	if (same == 0) {
		fields = sscanf(line + 5, "%*u %*u %15s", step);
		if (fields == 1)
			(void)snprintf(app->download_step, sizeof(app->download_step), "%s", step);
		return;
	}

	/* The bytes so far. */
	same = strncmp(line, "BYTES ", 6U);
	if (same == 0) {
		fields = sscanf(line + 6, "%llu %llu", &done, &total);
		if (fields == 2) {
			app->download_done = (uint64_t)done;
			app->download_total = (uint64_t)total;
		}
	}
}

/*
 * Takes the end of the download: a system downloaded has its catalog read
 * and S2 follows; one that never said DONE failed.
 */
static void
flow_download_ended(
	struct inst_app *app)
{
	int error;

	/* A download that never ended failed. */
	if (app->download_state == 1) {
		app->download_state = 3;
		if (app->download_message[0] == '\0')
			(void)snprintf(app->download_message, sizeof(app->download_message), "%s", kl_tr("The installer's helper did not answer."));
	}
	if (app->download_state != 2)
		return;

	/* The catalog of the system downloaded. */
	error = inst_catalog_read(&app->catalog);
	inst_packages_read(app);
	inst_log("PACKAGES list=[%s]", app->packages);
	inst_log("CATALOG error=%d units=%u items=%u licenses=%u", error, app->catalog.unit_count, app->catalog.item_count,
		 app->catalog.license_count);
	if (error != 0 || !app->catalog.read) {
		app->download_state = 3;
		(void)snprintf(app->download_message, sizeof(app->download_message), "%s", kl_tr("The downloaded system's list of what it holds cannot be read."));
		return;
	}

	/* S2 follows, when S1a is still shown. */
	if (app->screen == INST_S1A)
		inst_show(app, INST_S2);
}

/* Gives the words of why the releases or the download failed, by the helper's error. */
static const char *
flow_download_reason(
	int error)
{
	/* By the error the helper reported. */
	switch (error) {
	case EBADMSG:
		return "The download does not match the SHA-256 GitHub gives for the release. It was not used.";
	case ECANCELED:
		return "Stopped.";
	case ENOENT:
		return "The release is no longer offered.";
	case ENOSPC:
	case EFBIG:
		return "There is not enough memory to keep the downloaded system.";
	case EINVAL:
		return "The answer about the releases could not be understood.";
	default:
		break;
	}

	/* Anything else is the network's, or the server's. */
	return "The releases could not be reached. Check the network connection, then try again.";
}

/* Takes a line of a probe: a record, its end, or the helper's failure. */
static void
flow_probe_line(
	struct inst_app *app,
	char *line)
{
	int read;
	int same;

	/* A failure of the helper. */
	same = strncmp(line, "FAIL ", 5U);
	if (same == 0) {
		app->probe_state = 3;
		(void)snprintf(app->probe_message, sizeof(app->probe_message), "%s", line + 5);
		return;
	}

	/* A record, or the end that makes the list the one shown. */
	read = inst_probe_line(&app->incoming, line);
	if (read == 1)
		flow_probe_read(app);
}

/*
 * Makes a probe's list the one shown, and drops the choices it no longer
 * has: a disk that went, a partition marked or selected, a free space.
 */
static void
flow_probe_read(
	struct inst_app *app)
{
	const struct inst_disk *disk;
	int was_damaged;
	int damaged;

	/* Whether the disk chosen was already one whose table cannot be read. */
	was_damaged = 0;
	disk = inst_disk_find(&app->probe, app->disk);
	if (disk != NULL)
		was_damaged = inst_disk_damaged(disk);

	/* The list. */
	app->probe = app->incoming;
	app->probe_state = 2;

	/* Updates the system's name when the probe reported one. */
	if (app->probe.system_name[0] != '\0')
		(void)snprintf(app->os_name, sizeof(app->os_name), "%s", app->probe.system_name);

	/* A disk that went takes the choices made for it; else what went with a partition goes. */
	disk = inst_disk_find(&app->probe, app->disk);
	if (disk == NULL) {
		app->disk = 0;
		flow_forget_choices(app);
	} else {
		flow_forget_gone(app, disk);

		/* What was agreed to was said before the warning of an unread table. */
		damaged = inst_disk_damaged(disk);
		if (damaged && !was_damaged)
			app->erase_agreed = 0;
	}

	/* The new list is logged. */
	inst_log("PROBE read disks=%u parts=%u uefi=%d memory=%llu", app->probe.disk_count, app->probe.part_count, app->probe.uefi,
		 (unsigned long long)app->probe.memory);
}

/* Takes a line of the installation's answer: its steps, bytes, units, states and end. */
static void
flow_install_line(
	struct inst_app *app,
	char *line)
{
	unsigned long long done;
	unsigned long long total;
	unsigned step;
	unsigned steps;
	char name[32];
	char word[64];
	char *text;
	int error;
	int same;
	int matched;

	/* A step begun. */
	matched = sscanf(line, "STEP %u %u %31s", &step, &steps, name);
	if (matched == 3) {
		app->step = step;
		app->steps = steps;
		(void)snprintf(app->step_name, sizeof(app->step_name), "%s", name);
		inst_log("INSTALL step=%u/%u name=%s", step, steps, name);
		return;
	}

	/* The bytes unpacked. */
	matched = sscanf(line, "BYTES %llu %llu", &done, &total);
	if (matched == 2) {
		app->bytes_done = done;
		app->bytes_total = total;
		return;
	}

	/* The unit being unpacked. */
	matched = sscanf(line, "UNIT %63s", word);
	if (matched == 1) {
		(void)snprintf(app->unit_name, sizeof(app->unit_name), "%s", word);
		return;
	}

	/* What the disk holds: the loader's place, the boot entry, and the rest for S10. */
	inst_log("INSTALL %s", line);
	matched = sscanf(line, "STATE loader %255s", app->loader_path);
	if (matched == 1)
		return;
	matched = sscanf(line, "STATE boot-entry %7s", app->boot_entry);
	if (matched == 1)
		return;

	/* The helper's word that nothing was written, not listed; an earlier attempt that may have written overrules it. */
	same = strcmp(line, "STATE disk unchanged");
	if (same == 0) {
		if (!app->may_have_written)
			app->disk_unchanged = 1;

		/* The word is not listed as a state. */
		return;
	}

	/* The writes of a free range, listed once the table is written. */
	same = strncmp(line, "STATE table written", 19U);
	if (same == 0 && app->whole == 0)
		flow_record_free(app);

	/* Lists a state. */
	same = strncmp(line, "STATE ", 6U);
	if (same == 0) {
		if (app->state_count < INST_STATES_MAX) {
			(void)snprintf(app->states[app->state_count], INST_MESSAGE_MAX, "%s", line + 6);
			app->state_count++;
		}

		/* The line is listed or dropped; either way it is taken. */
		return;
	}

	/* The end: S11. */
	same = strcmp(line, "DONE");
	if (same == 0) {
		app->ended_us = kl_clock_us();
		inst_helper_end_session(app);
		inst_show(app, INST_S11);
		return;
	}

	/* The failure: S10 with the step that failed. */
	same = strncmp(line, "FAIL ", 5U);
	if (same == 0) {
		name[0] = '\0';
		error = 0;
		text = line + 5;
		matched = sscanf(text, "%31s %d", name, &error);
		if (matched == 2) {
			text = strchr(text, ' ');
			if (text != NULL)
				text = strchr(text + 1, ' ');
		}

		/* The words after the code are the text. */
		if (text == NULL)
			text = (char *)"";
		while (*text == ' ')
			text++;
		flow_failed(app, name, error, text);
	}
}

/* Shows S10 for a failed (or stopped) installation. */
static void
flow_failed(
	struct inst_app *app,
	const char *step,
	int error,
	const char *text)
{
	int same_check;
	int same_start;

	/* What failed, and whether it was the cancellation. */
	app->ended_us = kl_clock_us();
	app->canceled = 0;
	if (error == ECANCELED)
		app->canceled = 1;

	/* What S10 shows of it. */
	(void)snprintf(app->fail_step, sizeof(app->fail_step), "%s", step);
	app->fail_errno = error;
	(void)snprintf(app->fail_text, sizeof(app->fail_text), "%s", text);
	inst_log("INSTALL failed step=%s errno=%d", step, error);

	/* A failure past the check without the helper's word may have written the disk. */
	same_check = strcmp(step, "check");
	same_start = strcmp(step, "start");
	if (!app->disk_unchanged &&
	    same_check != 0 &&
	    same_start != 0)
		app->may_have_written = 1;

	/* The last page says what failed. */
	inst_show(app, INST_S10);
}

/* Gives the disk chosen on S2 as the last probe told it, or NULL. */
static const struct inst_disk *
flow_disk(
	const struct inst_app *app)
{
	/* None chosen. */
	if (app->disk == 0U)
		return NULL;

	/* The disk, unless it went. */
	return inst_disk_find(&app->probe, app->disk);
}

/* Gives the room of the root: what the ESP and the swap partition leave of the whole disk, or of the size asked of a free space. */
static uint64_t
flow_root_bytes(
	struct inst_app *app)
{
	const struct inst_disk *disk;
	const char *reason;
	uint64_t bytes;
	uint64_t taken;
	int sized;

	/* The disk. */
	disk = flow_disk(app);
	if (disk == NULL)
		return 0;

	/* The ESP and the swap partition of either layout. */
	taken = INST_ESP_BYTES + inst_whole_swap_bytes(app, disk);

	/* The whole disk: the tables' MiB come off too. */
	if (app->whole == 1) {
		bytes = inst_disk_bytes(disk);
		taken += 2U * INST_MIB;
	} else {
		sized = inst_free_size(app, &bytes, &reason);
		if (!sized)
			return 0;
	}

	/* Nothing left, or the root's room. */
	if (bytes <= taken)
		return 0;

	/* What the two leave is the root's. */
	return bytes - taken;
}

/* Writes a request's disk: "disk REGISTRATION NAME SECTOR-BYTES SECTORS DIGEST"; returns 0 or ENOSPC. */
static int
flow_disk_text(
	const struct inst_app *app,
	const struct inst_disk *disk,
	char *text,
	size_t size)
{
	int written;

	/* The application is not needed to write the disk. */
	(void)app;

	/* The disk as the screen saw it. */
	written = snprintf(text, size, "disk %u %s %u %llu %s", (unsigned)disk->registration, disk->name, (unsigned)disk->sector_bytes,
			   (unsigned long long)disk->sectors, disk->digest);
	if (written < 0 || (size_t)written >= size)
		return ENOSPC;

	/* Succeeded: the disk is written. */
	return 0;
}

/* Writes a tuple: REGISTRATION:START:SECTORS:PARTUUID. */
static void
flow_tuple_text(
	const struct inst_tuple *tuple,
	char *text,
	size_t size)
{
	/* The four, apart by colons. */
	(void)snprintf(text, size, "%u:%llu:%llu:%s", (unsigned)tuple->disk, (unsigned long long)tuple->start,
		       (unsigned long long)tuple->sectors, tuple->partuuid);
}

/* Appends " WORD LENGTH:VALUE", a person's text that no space or newline can break; returns 0 or ENOSPC. */
static int
flow_field(
	char *text,
	size_t size,
	size_t *used,
	const char *word,
	const char *value)
{
	size_t length;
	int error;

	/* The word and the length. */
	length = strlen(value);
	error = flow_append(text, size, used, " %s %lu:", word, (unsigned long)length);
	if (error != 0)
		return error;

	/* The bytes themselves. */
	if (*used + length + 1U > size)
		return ENOSPC;
	memcpy(text + *used, value, length);
	*used += length;
	text[*used] = '\0';

	/* Succeeded: the field is written. */
	return 0;
}

/* Appends formatted text to a request; returns 0 or ENOSPC. */
static int
flow_append(
	char *text,
	size_t size,
	size_t *used,
	const char *format,
	...)
{
	va_list arguments;
	int written;

	/* The text after what is there. */
	va_start(arguments, format);
	written = vsnprintf(text + *used, size - *used, format, arguments);
	va_end(arguments);
	if (written < 0 || (size_t)written >= size - *used)
		return ENOSPC;
	*used += (size_t)written;

	/* Succeeded: the text is appended. */
	return 0;
}

/* Sends the installation (after S8's dialog) and shows S9. */
static void
flow_install(
	struct inst_app *app)
{
	const struct inst_disk *disk;
	char *request;
	size_t used;
	unsigned count;
	unsigned i;
	uint64_t swap_bytes;
	int error;

	/* The disk; the request is large. */
	disk = flow_disk(app);
	if (disk == NULL)
		return;
	request = malloc(INST_REQUEST_MAX);
	if (request == NULL)
		return;

	/* "install DISK" and the layout. */
	used = 0;
	error = flow_append(request, INST_REQUEST_MAX, &used, "install ");
	if (error == 0)
		error = flow_disk_text(app, disk, request + used, INST_REQUEST_MAX - used);
	used = strlen(request);
	if (error == 0 && app->whole == 1) {
		swap_bytes = inst_whole_swap_bytes(app, disk);
		error = flow_append(request, INST_REQUEST_MAX, &used, " whole %llu %llu", (unsigned long long)INST_ESP_BYTES, (unsigned long long)swap_bytes);
	} else if (error == 0) {
		error = flow_free_layout(app, disk, request, &used);
	}

	/* The units: every one the choice installs. */
	count = 0;
	for (i = 0; i < app->catalog.unit_count; i++) {
		if (app->catalog.closure[i])
			count++;
	}

	/* How many, then each by its name. */
	if (error == 0)
		error = flow_append(request, INST_REQUEST_MAX, &used, " units %u", count);
	for (i = 0; i < app->catalog.unit_count && error == 0; i++) {
		if (app->catalog.closure[i])
			error = flow_append(request, INST_REQUEST_MAX, &used, " %s", app->catalog.unit[i].name);
	}

	/* The user, the password, the PIN, the automatic login and the hostname. */
	if (error == 0)
		error = flow_field(request, INST_REQUEST_MAX, &used, "user", app->user.text);
	if (error == 0)
		error = flow_field(request, INST_REQUEST_MAX, &used, "fullname", app->fullname.text);

	/* An account without a password has the recovery code in its place. */
	if (error == 0 && app->no_password)
		error = flow_field(request, INST_REQUEST_MAX, &used, "recovery", app->recovery);
	else if (error == 0)
		error = flow_field(request, INST_REQUEST_MAX, &used, "password", app->password.text);

	/* A Secure PIN goes as its line; its digits are not sent. */
	if (error == 0 && app->secure)
		error = flow_field(request, INST_REQUEST_MAX, &used, "secure-pin", app->secure_pin);
	else if (error == 0)
		error = flow_field(request, INST_REQUEST_MAX, &used, "pin", app->pin.text);
	if (error == 0) {
		if (app->autologin)
			error = flow_append(request, INST_REQUEST_MAX, &used, " autologin yes");
		else
			error = flow_append(request, INST_REQUEST_MAX, &used, " autologin no");
	}

	/* The hostname, whether the helper installs its default packages, and the end of the request. */
	if (error == 0)
		error = flow_field(request, INST_REQUEST_MAX, &used, "hostname", app->hostname.text);
	if (error == 0 && app->packages[0] != '\0' && app->packages_chosen)
		error = flow_append(request, INST_REQUEST_MAX, &used, " packages yes");
	else if (error == 0)
		error = flow_append(request, INST_REQUEST_MAX, &used, " packages no");
	if (error == 0)
		error = flow_append(request, INST_REQUEST_MAX, &used, "\n");

	/* The progress, and the request (the account's secrets forgotten once sent). */
	(void)snprintf(app->installed_user, sizeof(app->installed_user), "%s", app->user.text);
	app->step = 0;
	app->steps = 11;
	app->step_name[0] = '\0';
	app->bytes_done = 0;
	app->bytes_total = 0;
	app->unit_name[0] = '\0';
	app->stop_asked = 0;
	app->state_count = 0;
	app->disk_unchanged = 0;
	app->loader_path[0] = '\0';
	app->boot_entry[0] = '\0';
	app->started_us = kl_clock_us();
	if (error == 0) {
		inst_log("INSTALL request units=%u whole=%d", count, app->whole);
		error = inst_helper_request(app, disk->registration, INST_JOB_INSTALL, request);
	}

	/* The request held the account's secrets: wipes it, and the fields. */
	passkey_wipe(request, INST_REQUEST_MAX);
	free(request);
	flow_forget_passwords(app);
	if (error != 0) {
		flow_failed(app, "start", error, strerror(error));
		return;
	}

	/* The installation runs: shows its progress. */
	inst_show(app, INST_S9);
}

/*
 * Appends the layout of an installation into a free space: "free START
 * COUNT ESP-BYTES SWAP-BYTES delete N TUPLE...", the range in sectors.
 * Returns 0, EINVAL when no size may be installed, or ENOSPC.
 */
static int
flow_free_layout(
	struct inst_app *app,
	const struct inst_disk *disk,
	char *request,
	size_t *used)
{
	const struct inst_part *part;
	const char *reason;
	struct inst_tuple tuple;
	struct inst_room room;
	char tuple_text[160];
	uint64_t swap_bytes;
	uint64_t bytes;
	unsigned removed;
	unsigned i;
	int marked;
	int chosen;
	int sized;
	int error;

	/* The size asked and the free space it is made in. */
	sized = inst_free_size(app, &bytes, &reason);
	if (!sized)
		return EINVAL;

	/* The free space chosen. */
	chosen = inst_room_chosen(app, disk, &room);
	if (!chosen)
		return EINVAL;

	/* The range, the two sizes, and how many are deleted. */
	swap_bytes = inst_whole_swap_bytes(app, disk);
	removed = inst_removed_on(app, disk);
	error = flow_append(request, INST_REQUEST_MAX, used, " free %llu %llu %llu %llu delete %u", (unsigned long long)room.start,
			    (unsigned long long)(bytes / disk->sector_bytes), (unsigned long long)INST_ESP_BYTES, (unsigned long long)swap_bytes,
			    removed);

	/* Each partition deleted, by its tuple. */
	for (i = 0; i < disk->part_count && error == 0; i++) {
		part = &app->probe.part[disk->first_part + i];
		marked = inst_part_removed(app, part);
		if (!marked)
			continue;

		/* Its tuple, which the helper checks against the disk. */
		inst_tuple_of(part, &tuple);
		flow_tuple_text(&tuple, tuple_text, sizeof(tuple_text));
		error = flow_append(request, INST_REQUEST_MAX, used, " %s", tuple_text);
	}

	/* Why the layout did not fit, or 0. */
	if (error != 0)
		return error;

	/* Succeeded: the layout is written. */
	return 0;
}

/* Lists what the table's write did to a free space, for S10: each partition deleted, and the three made. */
static void
flow_record_free(
	struct inst_app *app)
{
	const struct inst_disk *disk;
	const struct inst_part *part;
	char line[256];
	char what[384];
	unsigned i;
	int marked;

	/* The disk as the screen showed it. */
	disk = flow_disk(app);
	if (disk == NULL)
		return;

	/* Each partition deleted. */
	for (i = 0; i < disk->part_count; i++) {
		part = &app->probe.part[disk->first_part + i];
		marked = inst_part_removed(app, part);
		if (!marked)
			continue;

		/* Its line, as S4 showed it. */
		inst_part_line(disk, part, line, sizeof(line));
		(void)snprintf(what, sizeof(what), "%s %s", kl_tr("Deleted:"), line);
		flow_record_write(app, what);
	}

	/* The three partitions, which the next run may delete. */
	flow_record_write(app, kl_tr("Three partitions were made in the free space."));
}

/* Chooses on entry to S4 the free space chosen before, or else the largest that holds an installation. */
static void
flow_room_default(
	struct inst_app *app)
{
	const struct inst_disk *disk;
	struct inst_room room;
	uint64_t least;
	int chosen;
	int found;

	/* The disk. */
	disk = flow_disk(app);
	if (disk == NULL)
		return;

	/* The choice made before stays, with what was typed. */
	chosen = inst_room_chosen(app, disk, &room);
	if (chosen)
		return;

	/* The largest that is enough; with none, nothing is chosen. */
	app->has_room = 0;
	least = inst_free_least_bytes(app);
	found = flow_largest_room(app, disk, least, &room);
	if (found)
		inst_room_choose(app, &room);
}

/* Gives the largest free space of at least `least` bytes (the first of equals); returns 1 with it, 0 when none. */
static int
flow_largest_room(
	const struct inst_app *app,
	const struct inst_disk *disk,
	uint64_t least,
	struct inst_room *room)
{
	struct inst_room all[INST_ROOMS_MAX];
	uint64_t largest;
	uint64_t bytes;
	unsigned count;
	unsigned i;

	/* Each free space that is enough, the largest kept. */
	count = inst_rooms(app, disk, all, INST_ROOMS_MAX);
	largest = 0U;
	for (i = 0; i < count; i++) {
		bytes = all[i].sectors * disk->sector_bytes;
		if (bytes < least || bytes <= largest)
			continue;

		/* The largest so far. */
		largest = bytes;
		*room = all[i];
	}

	/* None is enough. */
	if (largest == 0U)
		return 0;

	/* Succeeded: the largest is given. */
	return 1;
}

/*
 * Puts a size in the field: whole GiB, else GiB with a tenth cut down, so
 * that what is read back is not past the free space.  When the cut would
 * make a size that holds an installation read back too small, the tenth
 * above is written while the free space has it, else the size in MiB.
 */
static void
flow_size_set(
	struct inst_app *app,
	uint64_t bytes)
{
	const struct inst_disk *disk;
	struct inst_room room;
	char text[32];
	uint64_t tenths;
	uint64_t read_back;
	uint64_t least;
	int chosen;
	int error;

	/* Whole GiB say it exactly. */
	if (bytes % INST_GIB == 0U) {
		(void)snprintf(text, sizeof(text), "%llu GiB", (unsigned long long)(bytes / INST_GIB));
		kl_field_set(&app->room_size, text);
		return;
	}

	/* GiB with a tenth, cut down, and what that reads back as. */
	tenths = bytes * 10U / INST_GIB;
	flow_size_tenths(tenths, text, sizeof(text));
	error = inst_size_parse(text, &read_back);
	least = inst_free_least_bytes(app);
	if (error != 0 ||
	    (bytes >= least &&
	     read_back < least)) {
		/* The tenth above, when the free space chosen holds it. */
		disk = flow_disk(app);
		chosen = 0;
		if (disk != NULL)
			chosen = inst_room_chosen(app, disk, &room);

		/* The tenth above, read back to check it. */
		flow_size_tenths(tenths + 1U, text, sizeof(text));
		error = inst_size_parse(text, &read_back);
		if (error != 0 ||
		    !chosen ||
		    read_back > room.sectors * disk->sector_bytes)
			(void)snprintf(text, sizeof(text), "%llu MiB", (unsigned long long)(bytes / INST_MIB));
	}

	/* The field holds it. */
	kl_field_set(&app->room_size, text);
}

/* Writes a number of tenths of a GiB, such as "135.7 GiB". */
static void
flow_size_tenths(
	uint64_t tenths,
	char *text,
	size_t size)
{
	/* The whole part and the tenth. */
	(void)snprintf(text, size, "%llu.%llu GiB", (unsigned long long)(tenths / 10U), (unsigned long long)(tenths % 10U));
}

/* Lists a change written to the disk for S10. */
static void
flow_record_write(
	struct inst_app *app,
	const char *what)
{
	/* A change with words, while the list has room. */
	if (what[0] == '\0' || app->write_count >= INST_WRITES_MAX)
		return;
	(void)snprintf(app->writes[app->write_count], INST_MESSAGE_MAX, "%s", what);
	app->write_count++;
}

/* Forgets what was chosen on S4 and agreed to on S8 (another disk, or to start over). */
static void
flow_forget_choices(
	struct inst_app *app)
{
	/* The marks, the free space and its size, the selection, the agreement. */
	app->removed_count = 0U;
	app->room_start = 0U;
	app->has_room = 0;
	app->has_selected = 0;
	app->erase_agreed = 0;
	kl_field_set(&app->room_size, "");
}

/* Forgets the marks, the selection and the free space a new list of the disks no longer has. */
static void
flow_forget_gone(
	struct inst_app *app,
	const struct inst_disk *disk)
{
	const struct inst_part *part;
	struct inst_room room;
	unsigned kept;
	unsigned i;
	int chosen;

	/* The marks whose partition is still there. */
	kept = 0U;
	for (i = 0; i < app->removed_count; i++) {
		part = inst_part_find(&app->probe, &app->removed[i]);
		if (part == NULL)
			continue;

		/* Kept, in the same order. */
		app->removed[kept] = app->removed[i];
		kept++;
	}

	/* A mark gone changes what is deleted, so the agreement goes. */
	if (kept != app->removed_count)
		app->erase_agreed = 0;

	/* The marks that are left. */
	app->removed_count = kept;

	/* The partition selected. */
	if (app->has_selected) {
		part = inst_part_find(&app->probe, &app->selected);
		if (part == NULL)
			app->has_selected = 0;
	}

	/* The free space chosen. */
	if (app->has_room) {
		chosen = inst_room_chosen(app, disk, &room);
		if (!chosen)
			app->has_room = 0;
	}
}

/* Forgets the password, the PIN, the Secure PIN's line and the recovery code (after the installation was sent). */
static void
flow_forget_passwords(
	struct inst_app *app)
{
	/* Each field's text, wiped. */
	memset(&app->password, 0, sizeof(app->password));
	memset(&app->password_again, 0, sizeof(app->password_again));
	app->password.secret = 1;
	app->password_again.secret = 1;
	flow_forget_pin(app);
}

/*
 * Wipes the two typings of the PIN, and with them what was made of the PIN
 * before (a Secure PIN's line, the recovery code).  The fields show dots and
 * are plain, so that neither an input method nor the keyboard on the screen
 * comes up.
 */
static void
flow_forget_pin(
	struct inst_app *app)
{
	/* The line and the code go with the PIN. */
	passkey_wipe(app->secure_pin, sizeof(app->secure_pin));
	passkey_wipe(app->recovery, sizeof(app->recovery));

	/* Each field's text, wiped. */
	memset(&app->pin, 0, sizeof(app->pin));
	memset(&app->pin_again, 0, sizeof(app->pin_again));
	app->pin.secret = 1;
	app->pin_again.secret = 1;
	app->pin.plain = 1;
	app->pin_again.plain = 1;
	kl_field_set_limit(&app->pin, FLOW_PIN_MAX);
	kl_field_set_limit(&app->pin_again, FLOW_PIN_MAX);
}

/* Starts S7b from the first typing, both fields empty, saying what the note says. */
static void
flow_pin_start(
	struct inst_app *app,
	enum inst_pin_note note)
{
	/* The typings are forgotten, and the field is given the keyboard. */
	flow_forget_pin(app);
	app->pin_second = 0;
	app->pin_note = note;
	app->pin_focus = 1;
}

/*
 * Decides on S7a's Next whether the PIN is a Secure PIN: when the running
 * system has a security chip and the disk chosen stays in this computer.
 */
static void
flow_secure_decide(
	struct inst_app *app)
{
	const struct inst_disk *disk;
	int status;
	int secure;
	int same;

	/* The chip's node, and a disk that is not a removable one. */
	secure = 0;
	disk = flow_disk(app);
	status = access(INST_SECURITY_NODE, F_OK);
	if (status == 0 && disk != NULL) {
		same = strcmp(disk->kind, "removable");
		if (same != 0)
			secure = 1;
	}

	/* A Secure PIN starts without a password; a choice made while it stays one is kept. */
	if (secure && !app->secure)
		app->no_password = 1;
	if (!secure)
		app->no_password = 0;

	/* A refusal of an earlier try is not told again. */
	app->secure = secure;
	app->pin_word[0] = '\0';
	inst_log("PIN secure=%d", secure);
}

/*
 * Asks the running system's passkey for the line of a Secure PIN of the
 * user, and wipes the digits: from then on the line stands for them.
 */
static void
flow_secure_make(
	struct inst_app *app)
{
	char request[128];
	int written;
	int error;

	/* "make-line", the account's name and uid, and the PIN, a line each. */
	written = snprintf(request, sizeof(request), "make-line\n%s\n%ld\n%s\n", app->user.text, FLOW_DEFAULT_UID, app->pin.text);
	error = EINVAL;
	if (written > 0 && (size_t)written < sizeof(request))
		error = inst_helper_passkey(app, request);
	passkey_wipe(request, sizeof(request));
	flow_forget_pin(app);

	/* passkey that could not be asked. */
	if (error == EBUSY) {
		flow_secure_failed(app, "busy");
		return;
	} else if (error != 0) {
		flow_secure_failed(app, "internal");
		return;
	}

	/* The page waits for the answer. */
	app->pin_note = INST_PIN_MAKING;
}

/* Takes passkey's line: "ok line=LINE", or "fail WORD". */
static void
flow_secure_line(
	struct inst_app *app,
	const char *line)
{
	enum inst_dialog dialog;
	size_t length;
	int same;

	/* An answer that comes after the page was left is thrown away. */
	if (app->screen != INST_S7B || app->pin_note != INST_PIN_MAKING)
		return;

	/* The line, kept for the installation; a dialog open over the page stays. */
	same = strncmp(line, "ok line=", 8U);
	if (same == 0) {
		line += 8;
		length = strlen(line);
		if (length == 0U || length >= sizeof(app->secure_pin)) {
			flow_secure_failed(app, "internal");
			return;
		}
		memcpy(app->secure_pin, line, length + 1U);
		app->pin_note = INST_PIN_QUIET;
		dialog = app->dialog;
		inst_show(app, INST_S7C);
		app->dialog = dialog;
		return;
	}

	/* A refusal, with its word. */
	same = strncmp(line, "fail ", 5U);
	if (same == 0)
		flow_secure_failed(app, line + 5);
}

/* Turns S7b into a PIN's page that says why there is no Secure PIN. */
static void
flow_secure_failed(
	struct inst_app *app,
	const char *word)
{
	/* The word, and no Secure PIN: the account takes a password too. */
	(void)snprintf(app->pin_word, sizeof(app->pin_word), "%s", word);
	app->secure = 0;
	app->no_password = 0;

	/* The digits are typed again. */
	flow_pin_start(app, INST_PIN_CHIP);
	app->dirty = 1;
	inst_log("PIN secure failed word=%s", app->pin_word);
}

/*
 * Shows S7d with the recovery code, making one when none was made for this
 * PIN.  When none can be made, S7c stays and asks for a password instead.
 */
static void
flow_code_show(
	struct inst_app *app)
{
	int error;

	/* The code already made is shown again. */
	if (app->recovery[0] == '\0') {
		error = passkey_recovery_make(app->recovery);
		if (error != 0) {
			inst_log("RECOVERY make errno=%d", error);
			app->no_password = 0;
			app->dirty = 1;
			return;
		}
	}

	/* The page of the code. */
	inst_show(app, INST_S7D);
}

/* Reports whether a login name follows account-admin's rule (not root). */
static int
flow_name_valid(
	const char *name)
{
	size_t i;
	char c;
	int same;

	/* A small letter first. */
	if (name[0] < 'a' || name[0] > 'z')
		return 0;

	/* Then small letters, digits, '-' and '_', up to the most. */
	for (i = 1; name[i] != '\0'; i++) {
		if (i >= FLOW_USER_MAX)
			return 0;
		c = name[i];
		if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')
			continue;
		return 0;
	}

	/* Not root. */
	same = strcmp(name, "root");
	if (same == 0)
		return 0;

	/* The name may be used. */
	return 1;
}

/* Reports whether a text has no control characters (nor a colon, unless allowed) and fits. */
static int
flow_text_valid(
	const char *text,
	size_t most,
	int colon)
{
	size_t i;
	unsigned char c;

	/* Each byte. */
	for (i = 0; text[i] != '\0'; i++) {
		if (i >= most)
			return 0;
		c = (unsigned char)text[i];
		if (c < 0x20U || c == 0x7fU)
			return 0;
		if (c == ':' && !colon)
			return 0;
	}

	/* The text may be used. */
	return 1;
}

/* Reports whether a hostname takes small letters, digits and '-', 1 to 63, not at either end. */
static int
flow_hostname_valid(
	const char *name)
{
	size_t length;
	size_t i;
	char c;

	/* Its length and its ends. */
	length = strlen(name);
	if (length == 0U || length > FLOW_HOSTNAME_MAX)
		return 0;
	if (name[0] == '-' || name[length - 1U] == '-')
		return 0;

	/* Each character. */
	for (i = 0; i < length; i++) {
		c = name[i];
		if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')
			continue;
		return 0;
	}

	/* The name may be used. */
	return 1;
}

/*
 * Reports whether a name is one of the system's own accounts: a name the
 * probe reported with a uid other than the default user's (uid 1000, whom
 * the installation's user replaces).
 */
static int
flow_system_user(
	const struct inst_app *app,
	const char *name)
{
	unsigned i;
	int same;

	/* Scans the probe's accounts for a non-default account with the same name. */
	for (i = 0U; i < app->probe.account_count && i < INST_ACCOUNTS_MAX; i++) {
		if (app->probe.account[i].uid == FLOW_DEFAULT_UID)
			continue;
		same = strcmp(app->probe.account[i].name, name);
		if (same == 0)
			return 1;
	}

	/* Not a system account. */
	return 0;
}
