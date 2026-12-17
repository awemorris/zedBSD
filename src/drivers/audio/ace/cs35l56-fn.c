/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CS35L56 speaker amplifier as an amplifier driver of the Intel ACE
 * controller.
 *
 * Each operation is a thin wrapper of the amplifier's own functions.  The
 * start also reads the firmware files that fit the machine and the amplifier
 * and applies them, which the controller used to do by name.  The controller
 * calls every operation with amp_mutex held, except that a quick pause is
 * called with the lock taken without waiting.
 */

#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/klog.h>
#include <uapi/errno.h>

#include "ace-fn.h"
#include "ace-internal.h"
#include "cs35l56-fn.h"

/*
 * How long the start waits for the root file system, and the largest firmware
 * file of an amplifier that is read.
 */
#define FN_ROOT_MS		30000U
#define FN_FILE_MAX		0x100000U

/* The largest speaker identifier that names a firmware file. */
#define FN_SPEAKER_ID_MAX	0x7FFFFFFFU

/*
 * The _ADR of the codec's smart-amplifier function, which carries the
 * speaker identifier among its vendor properties.
 *
 * Value(s) referenced: Linux 7.1 drivers/spi/spi-cs42l43.c
 * (cs42l43_find_xu_node, func_smart_amp).
 */
#define FN_SMART_AMP_FUNCTION	1U

/* The most file names one amplifier tries. */
#define FN_NAMES_MAX		4U

/*
 * The data of one amplifier: the amplifier itself and what the codec's list
 * said of it.
 *
 * One instance stands for one amplifier.  The controller allocates it with the
 * size the operations record states.  The list's values are copied at bind,
 * so the record that held them is not kept.
 */
struct cs35l56_fn {
	struct cs35l56 amp;
	unsigned number;
	uint32_t type;
	uint32_t select_mask;
};

/* Forward declarations of the static functions. */
static void fn_bind(void *priv, const struct ace_ctrl_bus *bus, const struct ace_fn_child *child, struct mutex *amp_mutex);
static int fn_probe(void *priv);
static int fn_start(void *priv, const struct ace_fn_env *env, const struct ace_fn_prop *parent_props, unsigned parent_prop_count, const struct ace_cancel *cancel, unsigned *ready);
static int fn_files(struct cs35l56_fn *fn, struct ace_fw_image *wmfw, struct ace_fw_image *bin, const char **wmfw_name, const char **bin_name, char names[][ACE_FW_NAME_MAX], const struct ace_cancel *cancel);
static int fn_verify(void *priv);
static int fn_play(void *priv, int quarter_db);
static void fn_give_up(void *priv);
static int fn_pause(void *priv, int quick);
static int fn_volume_set(void *priv, int quarter_db);
static int fn_check(void *priv, uint32_t *events);
static int fn_suspend(void *priv);
static int fn_shutdown(void *priv);

/*
 * The operations of the CS35L56 amplifier's driver.
 */
const struct ace_amp_ops cs35l56_fn_ops = {
	"cs35l56",
	sizeof(struct cs35l56_fn),
	fn_bind,
	fn_probe,
	fn_start,
	fn_verify,
	fn_play,
	fn_give_up,
	fn_pause,
	fn_volume_set,
	fn_check,
	fn_suspend,
	fn_shutdown
};

/*
 * Binds the amplifier to the codec's control bus and its chip select.
 *
 * The values of the codec's list that later steps use are copied; the list
 * record is the caller's.
 */
static void
fn_bind(
	void *priv,
	const struct ace_ctrl_bus *bus,
	const struct ace_fn_child *child,
	struct mutex *amp_mutex)
{
	struct cs35l56_fn *fn;

	fn = (struct cs35l56_fn *)priv;

	/* Keeps what the list said of this amplifier. */
	fn->number = child->number;
	fn->type = child->type;
	fn->select_mask = child->select_mask;

	/* The amplifier's side is its number and its chip select is the one the list gave. */
	cs35l56_bind_ctrl(&fn->amp, bus, child->number, child->select, amp_mutex);
}

/*
 * Reads what the amplifier says before and after a reset.
 *
 * The chip select mask the firmware gives the amplifier is logged so that it
 * can be compared with the pin that answered.
 */
static int
fn_probe(
	void *priv)
{
	struct cs35l56_fn *fn;
	struct cs35l56_identity identity;
	int error;

	fn = (struct cs35l56_fn *)priv;

	kern_logf("cs35l56: amp %u acpi type %#x spi mask %#x\n", fn->number,
		  (unsigned)fn->type, (unsigned)fn->select_mask);

	/* Reads the identity, and then resets it to learn its firmware state. */
	error = cs35l56_identify(&fn->amp, &identity);
	if (error == 0)
		error = cs35l56_probe_reset(&fn->amp, &identity);

	/* Reports the amplifier that could not be read. */
	if (error != 0) {
		kern_logf("cs35l56: amp %u probe failed: %d\n", fn->number, error);

		return error;
	}

	/* Succeeded: the amplifier answers. */
	return 0;
}

/*
 * Starts the amplifier: resets it, reads the firmware files that fit the
 * machine and applies them.
 *
 * *ready is set when the firmware runs and the amplifier can play.  An
 * amplifier that fails is logged and left out, which is not an error; only a
 * stop request is returned, as ECANCELED.
 */
static int
fn_start(
	void *priv,
	const struct ace_fn_env *env,
	const struct ace_fn_prop *parent_props,
	unsigned parent_prop_count,
	const struct ace_cancel *cancel,
	unsigned *ready)
{
	struct cs35l56_fn *fn;
	struct cs35l56_fw_state fw_state;
	struct cs35l56_fw_key key;
	struct ace_fw_image wmfw;
	struct ace_fw_image bin;
	char names[FN_NAMES_MAX][ACE_FW_NAME_MAX];
	const struct ace_fw_image *wmfw_use;
	const struct ace_fw_image *bin_use;
	const char *wmfw_name;
	const char *bin_name;
	const char *kind;
	unsigned long long uid_log;
	uint64_t uid;
	uint64_t speaker_id;
	unsigned speaker_found;
	unsigned names_count;
	int error;

	fn = (struct cs35l56_fn *)priv;

	/* Nothing is ready until the firmware runs. */
	*ready = 0;
	kern_memset(&wmfw, 0, sizeof(wmfw));
	kern_memset(&bin, 0, sizeof(bin));
	wmfw_name = NULL;
	bin_name = NULL;

	/* Resets it and learns whether its firmware runs. */
	error = cs35l56_start(&fn->amp, &fw_state, cancel);
	if (error != 0) {
		/* A failure is logged by the amplifier; the speaker goes without it. */
		if (error == ECANCELED)
			return ECANCELED;

		return 0;
	}

	/* The unique identifier is shown so a calibration can be matched to it later. */
	uid = 0;
	(void)cs35l56_uid_build(fw_state.otp, &uid);
	uid_log = (unsigned long long)uid;
	kern_logf("cs35l56: amp %u uid %#llx\n", fn->number, uid_log);

	/* Says which files fit this amplifier on this machine. */
	kern_memset(&key, 0, sizeof(key));
	key.ssid = ((uint32_t)env->ssid_vendor << 16) | (uint32_t)env->ssid_device;
	key.rev = (unsigned)(fw_state.revid & 0xFFU);
	key.secured = fw_state.secured;
	key.reinit = fw_state.fw_missing == 0U ? 1U : 0U;
	key.fw_version = fw_state.fw_ver & 0xFFFFFFU;
	key.speaker_id = -1;
	key.side = fn->number;

	/* The speaker identifier of the machine, when the firmware gives one in range. */
	speaker_id = 0;
	speaker_found = 0;
	error = ace_fn_prop_find(parent_props, parent_prop_count, FN_SMART_AMP_FUNCTION,
				 "01fa-spk-id-val", 0xFFFFFFFFU, &speaker_id, &speaker_found);
	if (error == 0 && speaker_found != 0U && speaker_id <= FN_SPEAKER_ID_MAX)
		key.speaker_id = (int)speaker_id;

	kind = "patch";
	if (fw_state.fw_missing == 0U)
		kind = "reinit";

	/* Reads the files; an amplifier with none runs the firmware it has. */
	error = ace_fw_cs35l56_names(&key, names, FN_NAMES_MAX, &names_count);
	if (error == 0)
		error = fn_files(fn, &wmfw, &bin, &wmfw_name, &bin_name, names, cancel);
	else
		kern_logf("cs35l56: amp %u firmware names failed: %d\n", fn->number, error);

	if (error == ECANCELED) {
		ace_fw_free(&wmfw);
		ace_fw_free(&bin);

		return ECANCELED;
	}

	/* Names the files, so the log says which firmware an amplifier runs. */
	if (wmfw_name == NULL && bin_name == NULL)
		kern_logf("cs35l56: amp %u firmware %s file none\n", fn->number, kind);
	if (wmfw_name != NULL)
		kern_logf("cs35l56: amp %u firmware %s file %s\n", fn->number, kind, wmfw_name);
	if (bin_name != NULL)
		kern_logf("cs35l56: amp %u firmware %s file %s\n", fn->number, kind, bin_name);

	/* Applies what was read. */
	wmfw_use = NULL;
	if (wmfw.data != NULL)
		wmfw_use = &wmfw;

	bin_use = NULL;
	if (bin.data != NULL)
		bin_use = &bin;

	error = cs35l56_fw_apply(&fn->amp, wmfw_use, bin_use, NULL, cancel);

	ace_fw_free(&wmfw);
	ace_fw_free(&bin);

	if (error == ECANCELED)
		return ECANCELED;

	if (error != 0)
		kern_logf("cs35l56: amp %u firmware failed: %d\n", fn->number, error);

	/* An amplifier whose firmware runs joins the speaker route. */
	if (error == 0 && fn->amp.state == CS35L56_READY)
		*ready = 1;

	/* Succeeded: the amplifier is ready or left out. */
	return 0;
}

/*
 * Reads the firmware files of an amplifier by the rules of the names: the
 * program image with the side qualifier first, then without it; a program
 * image found with the qualifier needs the tuning with it, and otherwise the
 * tuning is looked for with the qualifier and then without.
 *
 * The images are filled with what was read and *wmfw_name and *bin_name point
 * into names for the files found.  A missing file is not an error; a stop
 * request is returned as ECANCELED.  When the tuning the program image needs
 * is missing, neither is used.
 */
static int
fn_files(
	struct cs35l56_fn *fn,
	struct ace_fw_image *wmfw,
	struct ace_fw_image *bin,
	const char **wmfw_name,
	const char **bin_name,
	char names[][ACE_FW_NAME_MAX],
	const struct ace_cancel *cancel)
{
	unsigned with_side;
	int error;

	/* The files are on the root file system, which may not be mounted yet. */
	error = ace_fw_wait_root(cancel, FN_ROOT_MS);
	if (error == ECANCELED)
		return error;
	if (error != 0) {
		kern_logf("cs35l56: amp %u firmware files not read: %d\n", fn->number, error);

		return 0;
	}

	/* The program image, with the side qualifier first. */
	with_side = 0;
	error = ace_fw_load(names[0], FN_FILE_MAX, wmfw);
	if (error == 0) {
		*wmfw_name = names[0];
		with_side = 1;
	} else {
		if (error != ENOENT)
			kern_logf("cs35l56: amp %u %s not read: %d\n", fn->number, names[0], error);

		error = ace_fw_load(names[1], FN_FILE_MAX, wmfw);
		if (error == 0)
			*wmfw_name = names[1];
		else if (error != ENOENT)
			kern_logf("cs35l56: amp %u %s not read: %d\n", fn->number, names[1], error);
	}

	if (ace_cancel_requested(cancel) != 0)
		return ECANCELED;

	/* A program image found with the qualifier is tuned only with the qualifier. */
	error = ace_fw_load(names[2], FN_FILE_MAX, bin);
	if (error == 0) {
		*bin_name = names[2];
	} else {
		if (error != ENOENT)
			kern_logf("cs35l56: amp %u %s not read: %d\n", fn->number, names[2], error);

		if (with_side == 0U) {
			error = ace_fw_load(names[3], FN_FILE_MAX, bin);
			if (error == 0)
				*bin_name = names[3];
			else if (error != ENOENT)
				kern_logf("cs35l56: amp %u %s not read: %d\n", fn->number, names[3], error);
		}
	}

	/* The tuning the program image needs is missing: the program image alone is not used. */
	if (with_side != 0U && *bin_name == NULL) {
		kern_logf("cs35l56: amp %u tuning for %s is missing\n", fn->number, *wmfw_name);

		ace_fw_free(wmfw);
		*wmfw_name = NULL;
	}

	/* Succeeded: the files that exist are read. */
	return 0;
}

/*
 * Checks, after the codec's chip was reset, that the amplifier still has its
 * firmware.
 *
 * The amplifier is checked by reading its identity: it must answer and still
 * have its firmware.  Reading the identity changes the state, which a good
 * amplifier gets back.
 */
static int
fn_verify(
	void *priv)
{
	struct cs35l56_fn *fn;
	struct cs35l56_identity identity;
	enum cs35l56_state before;
	int error;

	fn = (struct cs35l56_fn *)priv;

	/* Reads the identity and keeps the state the amplifier had. */
	before = fn->amp.state;
	error = cs35l56_identify(&fn->amp, &identity);
	if (error == 0 && identity.fw_missing == 0U)
		fn->amp.state = before;
	else
		error = EIO;

	/* An amplifier that lost its firmware is set up again. */
	if (error != 0) {
		kern_logf("cs35l56: amp %u lost its firmware: %d\n", fn->number, error);

		return error;
	}

	/* Succeeded: the firmware still runs. */
	return 0;
}

/*
 * Gives the amplifier its level and starts playback.
 *
 * Only an amplifier that is ready to play and does not play yet starts; for
 * any other, nothing is done and EAGAIN says so.
 */
static int
fn_play(
	void *priv,
	int quarter_db)
{
	struct cs35l56_fn *fn;
	int error;

	fn = (struct cs35l56_fn *)priv;

	/* Only one that is ready to play and does not play yet starts. */
	if (fn->amp.state != CS35L56_READY)
		return EAGAIN;

	/* The level goes first, so the sound does not start at a stale one. */
	error = cs35l56_volume_set(&fn->amp, quarter_db);
	if (error == 0)
		error = cs35l56_play(&fn->amp);
	if (error != 0)
		return error;

	/* Succeeded: the amplifier plays. */
	return 0;
}

/*
 * Marks the amplifier as failed, so nothing plays through it.
 */
static void
fn_give_up(
	void *priv)
{
	struct cs35l56_fn *fn;

	fn = (struct cs35l56_fn *)priv;

	/* A failed amplifier is not started again until it is set up. */
	fn->amp.state = CS35L56_FAILED;
}

/*
 * Pauses the amplifier.
 *
 * A quick pause is the one a reboot makes: the caller tried the lock without
 * waiting and the amplifier is shut down without waiting for the bus.  Any
 * other pause only has something to do while the amplifier plays.
 */
static int
fn_pause(
	void *priv,
	int quick)
{
	struct cs35l56_fn *fn;
	int error;

	fn = (struct cs35l56_fn *)priv;

	/* A reboot does not wait for a transfer another thread has in flight. */
	if (quick != 0) {
		error = cs35l56_shutdown(&fn->amp);
		if (error != 0)
			return error;

		/* Succeeded: the amplifier was shut down. */
		return 0;
	}

	/* An amplifier that does not play has nothing to pause. */
	if (fn->amp.state != CS35L56_PLAYING)
		return 0;

	error = cs35l56_pause(&fn->amp);
	if (error != 0)
		return error;

	/* Succeeded: the amplifier is paused. */
	return 0;
}

/*
 * Sets the playback level of the amplifier.
 */
static int
fn_volume_set(
	void *priv,
	int quarter_db)
{
	struct cs35l56_fn *fn;
	int error;

	fn = (struct cs35l56_fn *)priv;

	/* The amplifier remembers the level and writes it when it can. */
	error = cs35l56_volume_set(&fn->amp, quarter_db);
	if (error != 0)
		return error;

	/* Succeeded: the level is set. */
	return 0;
}

/*
 * Looks for a protection event while the amplifier plays.
 *
 * An amplifier that does not play reports none.  A failed read and an event
 * are logged here, where the amplifier is named.
 */
static int
fn_check(
	void *priv,
	uint32_t *events)
{
	struct cs35l56_fn *fn;
	int error;

	fn = (struct cs35l56_fn *)priv;

	/* Only an amplifier that plays can raise an event. */
	*events = 0;
	if (fn->amp.state != CS35L56_PLAYING)
		return 0;

	/* Reads the protection status. */
	error = cs35l56_check(&fn->amp, events);
	if (error != 0) {
		kern_logf("cs35l56: amp %u check failed: %d\n", fn->number, error);

		return error;
	}

	/* Names the event, so the log says why the amplifier was paused. */
	if (*events != 0U)
		kern_logf("cs35l56: amp %u protection event %#x\n", fn->number, (unsigned)*events);

	/* Succeeded: *events holds the protection bits. */
	return 0;
}

/*
 * Prepares the amplifier for suspend.
 */
static int
fn_suspend(
	void *priv)
{
	struct cs35l56_fn *fn;
	int error;

	fn = (struct cs35l56_fn *)priv;

	/* The amplifier settles before the codec's clock that feeds it goes. */
	error = cs35l56_suspend(&fn->amp);
	if (error != 0)
		return error;

	/* Succeeded: the amplifier is suspended. */
	return 0;
}

/*
 * Pauses the amplifier for a reboot or power-off without waiting for locks.
 */
static int
fn_shutdown(
	void *priv)
{
	struct cs35l56_fn *fn;
	int error;

	fn = (struct cs35l56_fn *)priv;

	/* The amplifier is paused if the bus can be taken at once. */
	error = cs35l56_shutdown(&fn->amp);
	if (error != 0)
		return error;

	/* Succeeded: the amplifier is paused. */
	return 0;
}
