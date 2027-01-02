/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Keiland's system extension in the compositor (WS131 p010, plan/ws131/
 * design.md section 4; libkeiland/system/kl-system-protocol.h): the manager, and the
 * network, the sound, the power, the devices and the account it gives
 * clients.  The settings are settings.c's.
 *
 * The account (ws160-p002): a client's set_password goes to
 * libkeiland-backend on the file I/O thread (io.c; a password's hash may
 * take seconds), one change at a time (busy otherwise), and its result to
 * the asking object when the thread is done.  The passwords are wiped from the request's bytes, the
 * copies and the job as soon as they are handed on, and never logged.
 *
 * The compositor holds the system: the network through network.c's watch
 * (one request at a time, the system bar's included), the sound through
 * volume.c's link to the sound service, the power through
 * libkeiland-backend.  A client asks; the compositor carries it out, tells
 * every object of the kind the change, and answers the asking object with
 * one result.
 *
 * Nothing here waits on the disk, the network daemon or the system bus in
 * the event loop (WS131 review 7): a key is saved on the file I/O thread,
 * and the network's details (the interfaces, the DNS servers, the saved
 * networks, read from the kernel and files) and the power's state
 * (logind's answers on Linux) are read on the device I/O thread (io.c),
 * one reading of each at a time; a key is not saved while the details
 * are read, nor the details read while a key is saved.  The system bar
 * saves its keys and learns the saved networks the same way (WS131
 * p011).  A key is never written to the log.
 *
 * A key saved is joined in three steps within the one request (design.md
 * section 4.1 item 4): the key is saved, the network daemon is told the
 * saved networks changed, and the network is joined; the client hears one
 * result, at the end.  A step the system bar's request holds up is sent
 * again on the next pass.
 *
 * The details are no request of the daemon's: they are read whenever the
 * thread is free (a key waiting to be saved goes first), and every object
 * that asked meanwhile hears the same reading.
 *
 * A network object that shows the networks around asks for scans
 * (set_scanning, ws089-p021): network.c counts each such object once, with
 * the system bar's open menu, and keeps the radios scanning while the
 * count is not 0.  An object's going (its destroy, or its client's end)
 * takes its asking away, and so does a minute without its asking again
 * (SYSTEM_SCAN_MS).
 */

#include "kwl.h"
#include "confirm-ask.h"
#include "key-ask.h"
#include "media.h"

#include "userland/desktop/libkeiland/system/kl-system-protocol.h"
#include "userland/desktop/paths.h"
#include "userland/desktop/wayland/backend/keiland-backend.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* A parameter a function does not use. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* The longest string a request may carry, with its NUL; a longer one is malformed. */
#define SYSTEM_WIRE_TEXT_MAX	4096U

/* The largest event payload this file sends. */
#define SYSTEM_EVENT_MAX	512U

/*
 * How long one asking for scans holds, in milliseconds (ws089-p021, the
 * user's decision of 2026-10-05): a client asks again more often while it
 * shows the networks around, and an asking it does not renew ends, so that
 * a client that stopped without saying so (hung) cannot keep the radios
 * scanning.  A client that ends is let go at once (kwl_system_network_gone).
 */
#define SYSTEM_SCAN_MS		60000U

/* The most objects waiting for the details at once; one more is answered busy. */
#define SYSTEM_DETAILS_WAITING	8U

/* The network work waiting (the stage of struct system_network_wait). */
#define SYSTEM_NETWORK_IDLE	0U
#define SYSTEM_NETWORK_REQUEST	1U	/* a request of the daemon's, waiting for its answer */
#define SYSTEM_NETWORK_QUEUED	2U	/* a key waits for the network's thread to be done with the details */
#define SYSTEM_NETWORK_SAVING	3U	/* the file I/O thread saves the key */
#define SYSTEM_NETWORK_PROFILES	4U	/* the daemon is told the saved networks changed */
#define SYSTEM_NETWORK_JOINING	5U	/* the network of the saved key is joined */
#define SYSTEM_NETWORK_RETRY	6U	/* a step the system bar's request held up, sent again when it is done */

/* What the key's work on the file I/O thread does (the op of struct system_network_wait and of struct system_key_job). */
#define SYSTEM_KEY_STAGE	0U	/* the key is saved as a profile the automatic search does not join, and what it replaced is kept */
#define SYSTEM_KEY_COMMIT	1U	/* the join worked: the profile becomes automatic */
#define SYSTEM_KEY_ROLLBACK	2U	/* the join failed: the store is put back as it was */

/* The error value that stands for a store that could not be written (the compositor's own, no errno value; answered as not_saved). */
#define SYSTEM_STORE_FAILED	KWL_NETWORK_STORE_FAILED

/*
 * The account's job on the file I/O thread (ws160-p002): what it does (a
 * password change, or an administrator's change, ws089-p026), the
 * passwords (current is the administrator's own for an administration)
 * and the administration's operation (wiped when the change is made), its
 * answer and a refusal's word, and who asked (the client's number, the
 * object and the request's number).  The event loop fills the inputs and
 * reads the outputs; the thread has it between the two.
 */
struct system_account_job {
	struct kwl_lane_job lane;
	unsigned administer;
	char current[KL_SYSTEM_PASSWORD_MAX + 1U];
	char fresh[KL_SYSTEM_PASSWORD_MAX + 1U];
	char operation[KL_SYSTEM_OPERATION_MAX + 1U];
	char reason[KL_SYSTEM_REASON_MAX + 1U];
	int error;
	uint64_t client;
	uint32_t object;
	uint32_t number;
};

/* Whether an account's change was given and is not answered yet (one at a time); the event loop's. */
static unsigned system_account_busy;

/*
 * A key's work on the file I/O thread: what it does, the network, the key
 * a stage saves, what a stage replaced (a stage's answer, a rollback's
 * input), and how it went.  The key and the earlier key are wiped when the
 * job is done.
 */
struct system_key_job {
	struct kwl_lane_job lane;
	unsigned op;
	char ssid[KL_BACKEND_NETWORK_SSID_MAX];
	char key[KL_BACKEND_NETWORK_KEY_MAX + 1U];
	struct kl_backend_network_undo undo;
	int error;
};

/* The network's details as one reading found them: the interfaces, the DNS servers and the saved networks. */
struct system_details {
	struct kl_backend_network_link links[KL_BACKEND_NETWORK_LINKS_MAX];
	size_t link_count;
	char dns[KL_BACKEND_NETWORK_DNS_MAX][KL_BACKEND_NETWORK_ADDRESS_MAX];
	size_t dns_count;
	char saved[KL_BACKEND_NETWORK_SCAN_MAX][KL_BACKEND_NETWORK_SSID_MAX];
	size_t saved_count;
};

/* A reading of the details on the device I/O thread. */
struct system_details_job {
	struct kwl_lane_job lane;
	struct system_details read;
};

/* A reading of the power's state on the device I/O thread: the backend (open while the thread runs), and what it read. */
struct system_power_job {
	struct kwl_lane_job lane;
	struct kl_backend *backend;
	int error;
	struct kl_backend_power_state power;
};

/*
 * The network work waiting: the stage, the daemon's request it waits on
 * (retry: the one to send again), who asked -- the system bar (bar), or a
 * client by its number, its object (0 once the object went) and the
 * request's number -- the network, and while queued its key (wiped when
 * the file I/O thread is given it).
 *
 * A key is kept only when the join with it worked: op is the work the file
 * I/O thread is given next (queued) or is doing (saving), undo what the
 * first save replaced (kept to put back; wiped with the key), after whether
 * the daemon is told the saved networks changed for the second time (once
 * the join is settled; no join follows), staged whether the first save was
 * made (so that a failure before the join's answer puts the store back as
 * well), and final what the work ends with (an errno value or
 * SYSTEM_STORE_FAILED, 0 when it worked).
 */
struct system_network_wait {
	unsigned stage;
	unsigned request;
	unsigned bar;
	unsigned op;
	unsigned after;
	unsigned staged;
	int final;
	uint64_t client;
	uint32_t object;
	uint32_t number;
	char ssid[KL_BACKEND_NETWORK_SSID_MAX];
	char key[KL_BACKEND_NETWORK_KEY_MAX + 1U];
	struct kl_backend_network_undo undo;
};

/* The most mounts and ejects waiting for volumed's answer at once; one more is answered busy. */
#define SYSTEM_DEVICES_WAITING	8U

/* A PIN's fewest and most digits (ws172-p002). */
#define SYSTEM_PIN_MIN		4U
#define SYSTEM_PIN_MAX		6U

/* What the change that waits is (system_state.pin_kind): a PIN's or a key's change, what the keys are, a key's own operation, or adding a key. */
#define SYSTEM_PIN_CHANGE	0U
#define SYSTEM_PIN_KEYINFO	1U
#define SYSTEM_PIN_KEYOP	2U
#define SYSTEM_PIN_ADD_KEY	3U
#define SYSTEM_HOME_MAX		512U

/* What the notice of a changed PIN opens. */
#define SYSTEM_SIGN_IN_PAGE	KEILAND_BINDIR "/settings security-keys"

/* A mount or an eject waiting for volumed: the backend's number, and who asked (client, object, request). */
struct system_devices_wait {
	uint32_t request;
	uint64_t client;
	uint32_t object;
	uint32_t number;
};

/* An object waiting for the details: its client by number, its ID and the request's number. */
struct system_details_wait {
	uint64_t client;
	uint32_t object;
	uint32_t number;
};

/*
 * The extension's state that is no object's:
 *
 *   - the network work waiting, and what of the network is being told
 *     (network.c's changed bits, during kwl_system_network_changed only);
 *   - the objects waiting for the details (waiting, counted by
 *     details_count, bar for the system bar's saved networks) and those
 *     the reading under way answers (serving, serving_count, serving_bar);
 *   - whether the details are being read and the last reading
 *     (details_read, the objects it answers are sent it), and whether the
 *     power is being read;
 *   - what the objects were last told of the sound and the power (so that
 *     only a change is told): power_started once the first read of the
 *     power began, power_read once one ended (a power object made before
 *     then hears its first state at that end), power_again when the power
 *     changed (ws132-p003) and is to be read again once no read is under
 *     way;
 *   - Remote Login's request waiting for sessiond (sharing), and the PIN's
 *     change waiting for sessiond's answer (pin, ws163-p003, ws172-p002),
 *     which is a security key's addition or removal when pin_key is set
 *     (ws172-p003: its touch is told to the object), and a key's own
 *     operation by pin_kind (ws199-p001: SYSTEM_PIN_KEYINFO or
 *     SYSTEM_PIN_KEYOP, whose replug is told too);
 *   - the change of the PIN waiting for its end (change, change_waiting
 *     while sessiond has it, change_what the protocol's KL_SYSTEM_CHANGE_*),
 *     which the compositor's dialog asks the person about;
 *   - what the user has enrolled as sessiond last answered (enrolled_known,
 *     enrolled_pin, enrolled_keys, and the keys enrolled_list of
 *     enrolled_list_count), whether it is to be asked
 *     (enrolled_wanted) or is asked (enrolled_asked), and whether the WS163
 *     mock's ~/.config/keiland/pin has been removed (pin_file_gone);
 *   - the serial of the last done.
 *
 * One per process; only the event loop's thread touches it, but the jobs'
 * fields their comment names.
 */
struct system_state {
	struct system_network_wait wait;
	unsigned network_changed;
	struct system_details_wait details[SYSTEM_DETAILS_WAITING];
	unsigned details_count;
	unsigned details_bar;
	struct system_details_wait serving[SYSTEM_DETAILS_WAITING];
	unsigned serving_count;
	unsigned serving_bar;
	unsigned details_reading;
	struct system_details details_read;
	unsigned power_reading;
	struct kl_backend_audio_state audio;
	struct kl_backend_audio_endpoint audio_endpoints[KL_BACKEND_AUDIO_ENDPOINTS_MAX];
	size_t audio_endpoint_count;
	struct kl_backend_audio_format audio_formats[KL_BACKEND_AUDIO_FORMATS_MAX];
	size_t audio_format_count;
	unsigned audio_told;
	struct kl_backend_power_state power;
	unsigned power_started;
	unsigned power_read;
	unsigned power_again;
	struct system_devices_wait devices[SYSTEM_DEVICES_WAITING];
	unsigned devices_count;
	struct system_devices_wait sharing;
	unsigned sharing_waiting;
	unsigned rdp_query_chain;
	struct system_devices_wait pin;
	unsigned pin_waiting;
	unsigned pin_key;
	unsigned pin_kind;
	struct system_devices_wait change;
	unsigned change_waiting;
	uint32_t change_what;
	unsigned enrolled_known;
	unsigned enrolled_pin;
	unsigned enrolled_keys;
	unsigned enrolled_key_pin;
	unsigned enrolled_key_touch;
	unsigned enrolled_methods;
	struct kl_backend_key enrolled_list[KL_BACKEND_KEYS_MAX];
	size_t enrolled_list_count;
	unsigned enrolled_wanted;
	unsigned enrolled_asked;
	unsigned pin_file_gone;
	uint32_t serial;
};

/* The one state of the process, zero until the first use; the event loop's thread's (see struct system_state). */
static struct system_state system_state;

/*
 * The timer of the network objects' askings for scans: armed while any
 * object asks, for the earliest end of an asking (network_scanning_until),
 * when one not asked again within its minute is let go.  An asking made
 * again or ended meanwhile leaves it armed for the old end: it then arms
 * itself for the earliest end left, or for none.  Readied by the first
 * asking; the event loop's thread's.
 */
static struct kwl_timer system_scan_timer;

static int system_manager_request(struct kwl_object *manager, uint32_t opcode, const unsigned char *bytes, size_t size);
static int system_sharing_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
static void system_sharing_state(struct kwl_object *object);
static void system_sharing_rdp_state(struct kwl_object *object);
static int system_network_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
static int system_audio_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
static int system_power_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
static int system_devices_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
static int system_account_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
static int system_account_pin(struct kwl_object *object, const unsigned char *bytes, size_t size);
static int system_account_key(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
static int system_account_key_op(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
static int system_key_op_begin(struct kwl_object *object, uint32_t number, uint32_t opcode, const char *first, const char *second);
static struct kwl_object *system_pin_object(struct kwl_server *server, unsigned version);
static int system_account_change(struct kwl_object *object, const unsigned char *bytes, size_t size);
static int system_change_busy(struct kwl_server *server);
static unsigned system_change_origin(const struct kwl_client *client, struct kwl_object *surface);
static struct kwl_object *system_change_object(struct kwl_server *server);
static int system_key_options_begin(struct kwl_object *object, uint32_t number, const char *password, uint32_t key_pin, uint32_t key_touch);
static int system_account_methods(struct kwl_object *object, const unsigned char *bytes, size_t size);
static int system_methods_begin(struct kwl_object *object, uint32_t number, const char *password, uint32_t methods);
static int system_key_begin(struct kwl_object *object, uint32_t number, uint32_t opcode, const char *password, const char *argument, const char *pin);
static int system_pin_begin(struct kwl_object *object, uint32_t number, const char *current, const char *pin);
static int system_pin_valid(const char *pin);
static void system_account_enrolled(struct kwl_object *object);
static void system_enrolled_tick(struct kwl_server *server);
static void system_account_run(struct kwl_lane_job *job);
static void system_account_done(void *context, struct kwl_lane_job *job);
static void system_account_drop(struct kwl_lane_job *job);
static void system_key_run(struct kwl_lane_job *job);
static void system_key_done(void *context, struct kwl_lane_job *job);
static void system_key_taken(struct kwl_server *server, struct system_key_job *job);
static int system_key_error_of(int error);
static void system_key_drop(struct kwl_lane_job *job);
static int system_key_submit(struct kwl_server *server, struct system_network_wait *wait);
static void system_network_settle(struct kwl_server *server, int error, unsigned answered);
static void system_network_refused(struct kwl_server *server, const char *ssid);
static void system_network_step_failed(struct kwl_server *server, int error);
static uint32_t system_network_send(struct kwl_object *object, uint32_t number, uint32_t what, const char *ssid);
static int system_network_save_key(struct kwl_server *server, uint64_t client, uint32_t object, uint32_t number, unsigned bar, const char *ssid, const char *key);
static uint32_t system_network_details(struct kwl_object *object, uint32_t number);
static int system_network_wired(struct kwl_object *object, const unsigned char *bytes, size_t size);
static uint32_t system_network_wired_send(struct kwl_object *object, uint32_t number, const struct kl_backend_wired_config *config);
static void system_network_scanning(struct kwl_object *object, uint32_t on);
static void system_scanning_expire(struct kwl_server *server);
static void system_scan_fired(void *context, struct kwl_timer *timer);
static void system_network_step(struct kwl_server *server, unsigned request);
static void system_network_snapshot(struct kwl_object *object);
static void system_network_change(struct kwl_object *object);
static void system_network_state(struct kwl_object *object);
static void system_network_scan(struct kwl_object *object);
static void system_network_details_send(struct kwl_object *object);
static void system_network_inet6_send(struct kwl_object *object, const struct kl_backend_network_link *link);
static void system_network_finish(struct kwl_server *server, int error);
static void system_network_job_next(struct kwl_server *server);
static void system_details_read(struct kwl_server *server);
static void system_details_run(struct kwl_lane_job *job);
static void system_details_done(void *context, struct kwl_lane_job *job);
static void system_details_drop(struct kwl_lane_job *job);
static void system_details_take(struct kwl_server *server);
static void system_power_read(struct kwl_server *server);
static void system_power_run(struct kwl_lane_job *job);
static void system_power_done(void *context, struct kwl_lane_job *job);
static void system_power_drop(struct kwl_lane_job *job);
static void system_audio_state(struct kwl_object *object);
static void system_power_state(struct kwl_object *object);
static void system_devices_state(struct kwl_object *object);
static void system_devices_answers(struct kwl_server *server);
static struct kwl_object *system_devices_object(struct kwl_server *server, uint64_t number, uint32_t id);
static void system_tell(struct kwl_server *server, enum kwl_kind kind, void (*tell)(struct kwl_object *object), uint32_t done_opcode);
static struct kwl_object *system_network_object(struct kwl_server *server, uint64_t number, uint32_t id);
static void system_result(struct kwl_object *object, uint32_t opcode, uint32_t number, uint32_t applied);
static void system_done(struct kwl_object *object, uint32_t opcode);
static uint32_t system_result_of(int error);

/* The operations of an account's change on the file I/O thread. */
static const struct kwl_lane_ops system_account_ops = {
	system_account_run,
	system_account_done,
	system_account_drop
};

/* The operations of a reading of the details on the device I/O thread. */
static const struct kwl_lane_ops system_details_ops = {
	system_details_run,
	system_details_done,
	system_details_drop
};

/* The operations of a reading of the power on the device I/O thread. */
static const struct kwl_lane_ops system_power_ops = {
	system_power_run,
	system_power_done,
	system_power_drop
};

/* The operations of a key saved on the file I/O thread. */
static const struct kwl_lane_ops system_key_ops = {
	system_key_run,
	system_key_done,
	system_key_drop
};
static uint32_t system_network_result_of(int error);
static unsigned system_network_what(uint32_t what);
static void system_wipe(char *text, size_t size);
static size_t system_put_word(unsigned char *payload, size_t offset, uint32_t word);
static size_t system_put_string(unsigned char *payload, size_t offset, const char *text);
static int system_read_string(const unsigned char *bytes, size_t size, size_t offset, char **text, size_t *next);
static uint32_t system_word(const unsigned char *bytes, size_t offset);

/*
 * Tells a newly bound system manager what it offers: the settings, the
 * network, the sound, the power and the devices' frame.
 */
int
kwl_system_bind(
	struct kwl_object *manager)
{
	uint32_t bits;
	int administer;
	int printers;
	int managed;
	int elevate;
	int confirms;
	int error;

	/* Every part version 1 has. */
	bits = KL_SYSTEM_CAPABILITY_SETTINGS |
	    KL_SYSTEM_CAPABILITY_NETWORK |
	    KL_SYSTEM_CAPABILITY_AUDIO |
	    KL_SYSTEM_CAPABILITY_POWER |
	    KL_SYSTEM_CAPABILITY_DEVICES;

	/* The monitor, to a manager bound at version 2 (WS134 p012); the account, at version 4 (ws160-p002). */
	if (manager->version >= 2U)
		bits |= KL_SYSTEM_CAPABILITY_MONITOR;
	if (manager->version >= 4U)
		bits |= KL_SYSTEM_CAPABILITY_ACCOUNT;

	/* Remote Login, at version 7 (ws089-p025); the notifications, at version 13 (ws156-p002). */
	if (manager->version >= KL_SYSTEM_SINCE_SHARING)
		bits |= KL_SYSTEM_CAPABILITY_SHARING;
	if (manager->version >= KL_SYSTEM_SINCE_NOTIFY)
		bits |= KL_SYSTEM_CAPABILITY_NOTIFY;

	/* The arrivals of mail, at version 15 (ws169-p002). */
	if (manager->version >= KL_SYSTEM_SINCE_MAIL)
		bits |= KL_SYSTEM_CAPABILITY_MAIL;

	/* The phone, at version 16 (ws170-p004). */
	if (manager->version >= KL_SYSTEM_SINCE_PHONE)
		bits |= KL_SYSTEM_CAPABILITY_PHONE;

	/* The printers, at version 17 where the printer daemon is there (ws145-p003). */
	printers = kwl_printers_available();
	if (manager->version >= KL_SYSTEM_SINCE_PRINTERS && printers)
		bits |= KL_SYSTEM_CAPABILITY_PRINTERS;

	/* The displays, at version 18 (ws113-p005). */
	if (manager->version >= KL_SYSTEM_SINCE_DISPLAYS)
		bits |= KL_SYSTEM_CAPABILITY_DISPLAYS;

	/* What Settings reads of the computer, at version 21 (ws188-p002). */
	if (manager->version >= KL_SYSTEM_SINCE_MACHINE)
		bits |= KL_SYSTEM_CAPABILITY_MACHINE;

	/* Bluetooth, at version 23 (ws143-p006): the state says when there is no service or controller. */
	if (manager->version >= KL_SYSTEM_SINCE_BLUETOOTH)
		bits |= KL_SYSTEM_CAPABILITY_BLUETOOTH;

	/* The metadata library is unavailable on the login compositor. */
	if (manager->version >= KL_SYSTEM_SINCE_MEDIA && !manager->client->server->greeter)
		bits |= KL_SYSTEM_CAPABILITY_MEDIA;

	/* The administration of the accounts, at version 8 where the system has its tool (ws089-p026). */
	administer = kl_backend_account_can_administer();
	if (manager->version >= KL_SYSTEM_SINCE_ADMINISTER && administer)
		bits |= KL_SYSTEM_CAPABILITY_ADMINISTER;

	/* The PIN, at version 10 where a session manager checks the password (ws163-p003). */
	managed = kl_backend_session_managed(manager->client->server->backend);
	if (manager->version >= KL_SYSTEM_SINCE_PIN && managed)
		bits |= KL_SYSTEM_CAPABILITY_PIN;

	/* The change of the PIN and sign_in, at version 42 where the compositor's dialog is (confirm-ask.c). */
	confirms = kwl_confirm_ask_available(manager->client->server);
	if (manager->version >= KL_SYSTEM_SINCE_SIGN_IN && confirms)
		bits |= KL_SYSTEM_CAPABILITY_SIGN_IN;

	/* The admin actions, at version 37 in a session whose manager runs them (admin-ask.c). */
	elevate = kwl_admin_available(manager->client->server);
	if (manager->version >= KL_SYSTEM_SINCE_ADMIN && elevate)
		bits |= KL_SYSTEM_CAPABILITY_ELEVATE;
	error = kwl_emit(manager->client, manager->id, KL_SYSTEM_MANAGER_EVENT_CAPABILITIES, &bits, sizeof(bits));
	if (error != 0)
		return error;

	/* Succeeded: the client knows the capabilities. */
	return 0;
}

/*
 * Carries out a request of the manager, or of a network, sound, power or
 * devices object (a settings object's are settings.c's).
 */
int
kwl_system_request(
	struct kwl_object *object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	int error;

	/* Each kind of the extension's objects. */
	switch (object->kind) {
	case KWL_SYSTEM_MANAGER:
		error = system_manager_request(object, opcode, bytes, size);
		break;
	case KWL_SYSTEM_NETWORK:
		error = system_network_request(object, opcode, bytes, size);
		break;
	case KWL_SYSTEM_AUDIO:
		error = system_audio_request(object, opcode, bytes, size);
		break;
	case KWL_SYSTEM_POWER:
		error = system_power_request(object, opcode, bytes, size);
		break;
	case KWL_SYSTEM_DEVICES:
		error = system_devices_request(object, opcode, bytes, size);
		break;
	case KWL_SYSTEM_ACCOUNT:
		error = system_account_request(object, opcode, bytes, size);
		break;
	case KWL_SYSTEM_SHARING:
		error = system_sharing_request(object, opcode, bytes, size);
		break;
	case KWL_SYSTEM_NOTIFY:
		error = kwl_notify_request(object, opcode, bytes, size);
		break;
	case KWL_SYSTEM_MAIL:
		error = kwl_mail_request(object, opcode, bytes, size);
		break;
	case KWL_SYSTEM_PHONE:
		error = kwl_phone_request(object, opcode, bytes, size);
		break;
	case KWL_SYSTEM_PRINTERS:
		error = kwl_printers_request(object, opcode, bytes, size);
		break;
	case KWL_SYSTEM_DISPLAYS:
		error = kwl_displays_request(object, opcode, bytes, size);
		break;
	case KWL_SYSTEM_MACHINE:
		error = kwl_machine_request(object, opcode, bytes, size);
		break;
	case KWL_SYSTEM_BLUETOOTH:
		error = kwl_bluetooth_request(object, opcode, bytes, size);
		break;
	case KWL_SYSTEM_MEDIA:
		error = kwl_media_library_request(object, opcode, bytes, size);
		break;
	case KWL_SYSTEM_ADMIN:
		error = kwl_admin_request(object, opcode, bytes, size);
		break;
	default:
		error = EPROTO;
		break;
	}

	/* A malformed request ends the client. */
	if (error != 0)
		return error;

	/* Succeeded: the request is carried out, or answered. */
	return 0;
}

/*
 * Looks after the extension once a pass: the power read at the start, the
 * threads' finished jobs and the next ones, and the sound told when it
 * changed.
 */
void
kwl_system_tick(
	struct kwl_server *server)
{
	struct kl_backend_audio_state audio;
	unsigned changed;
	int differs;

	/* The power is read once at the start, so that the clients find its state known. */
	if (!system_state.power_started) {
		system_state.power_started = 1U;
		system_power_read(server);
	}

	/* The network's next work (the readings and the key saved are taken when their threads are done, io.c). */
	system_network_job_next(server);

	/* The power changed: read again once the read under way (begun before the change) is done (ws132-p003). */
	if (system_state.power_again && !system_state.power_reading) {
		system_state.power_again = 0U;
		system_power_read(server);
	}

	/* What the user has enrolled, asked of sessiond when it is wanted (ws172-p002). */
	system_enrolled_tick(server);

	/* The printers: the daemon's news and the answers (printers-shell.c, ws145-p003). */
	kwl_printers_tick(server);

	/* The computer's readings: the answers, a reading given up, the next (machine-shell.c, ws188-p002). */
	kwl_machine_tick(server);

	/* Bluetooth: the service's news, the answers and a pairing's questions (bluetooth-shell.c, ws143-p006). */
	kwl_bluetooth_tick(server);
	kwl_media_library_tick(server);

	/* The admin actions: a window that came to the front, the lock, the end of a wait (admin-ask.c). */
	kwl_admin_tick(server);

	/* The security key requests: their waits, the engine's news and the dialog (key-ask.c). */
	kwl_key_ask_tick(server);

	/* The dialog that confirms the person: the lock, the end of its wait (confirm-ask.c). */
	kwl_confirm_ask_tick(server);

	/* The phone: the paired phone's news, the answers and the messages (phone-shell.c, ws197-p004a). */
	kwl_phone_tick(server);

	/* The sound's playback streams: what came of them, to their clients (audio-stream.c, WS191). */
	kwl_audio_tick(server);

	/* The removable media: a new list to every devices object, and volumed's answers (media.c, ws132-p004). */
	changed = kwl_media_tick(server);
	if ((changed & KL_BACKEND_VOLUMES_CHANGED_LIST) != 0U)
		system_tell(server, KWL_SYSTEM_DEVICES, system_devices_state, KL_SYSTEM_DEVICES_EVENT_DONE);
	if ((changed & KL_BACKEND_VOLUMES_CHANGED_RESULT) != 0U)
		system_devices_answers(server);

	/* The online accounts: a notification for one that has to be signed in to again (accounts.c). */
	kwl_accounts_tick(server);
	kwl_online_daemons_tick(server);

	/* The sound as volume.c has it, told to every sound object when it changed. */
	{
		struct kl_backend_audio_endpoint endpoints[KL_BACKEND_AUDIO_ENDPOINTS_MAX];
		struct kl_backend_audio_format formats[KL_BACKEND_AUDIO_FORMATS_MAX];
		size_t endpoint_count;
		size_t format_count;
		int ep_differs;
		int fmt_differs;

		kwl_volume_audio_state(&audio);
		endpoint_count = kwl_volume_audio_endpoints(endpoints, KL_BACKEND_AUDIO_ENDPOINTS_MAX);
		format_count = kwl_volume_audio_formats(formats, KL_BACKEND_AUDIO_FORMATS_MAX);
		differs = memcmp(&audio, &system_state.audio, sizeof(audio));
		ep_differs = endpoint_count != system_state.audio_endpoint_count ||
		    (endpoint_count > 0U &&
		    memcmp(endpoints, system_state.audio_endpoints,
			endpoint_count * sizeof(endpoints[0])) != 0);
		fmt_differs = format_count != system_state.audio_format_count ||
		    (format_count > 0U &&
		    memcmp(formats, system_state.audio_formats,
			format_count * sizeof(formats[0])) != 0);
		if (differs != 0 || ep_differs || fmt_differs || !system_state.audio_told) {
			system_state.audio = audio;
			system_state.audio_endpoint_count = endpoint_count;
			if (endpoint_count > 0U) {
				memcpy(system_state.audio_endpoints, endpoints,
				    endpoint_count * sizeof(endpoints[0]));
			}
			system_state.audio_format_count = format_count;
			if (format_count > 0U) {
				memcpy(system_state.audio_formats, formats,
				    format_count * sizeof(formats[0]));
			}
			system_state.audio_told = 1U;
			system_tell(server, KWL_SYSTEM_AUDIO, system_audio_state, KL_SYSTEM_AUDIO_EVENT_DONE);
		}
	}
}

/*
 * Tells every network object what network.c's watch found changed (the
 * state, the scan); network.c calls it after it read them.
 */
void
kwl_system_network_changed(
	struct kwl_server *server,
	unsigned changed)
{
	/* Nothing a network object shows. */
	if ((changed & (KL_BACKEND_NETWORK_CHANGED_STATE | KL_BACKEND_NETWORK_CHANGED_SCAN)) == 0U)
		return;

	/* The new state and the new scan, with one done: one change. */
	system_state.network_changed = changed;
	system_tell(server, KWL_SYSTEM_NETWORK, system_network_change, KL_SYSTEM_NETWORK_EVENT_DONE);
	system_state.network_changed = 0U;
}

/*
 * Takes the network daemon's answer when the request was the extension's:
 * a client's result, or the next step of a saved key.  Returns 1 when it
 * was the extension's (network.c then only sends what waits in its slot),
 * 0 when it was the system bar's -- its own requests, and the join of a
 * key the bar saved, which network.c follows as its own join.  A join
 * of a network that was saved, which the network refused for its key
 * (EACCES), removes the saved key, for the extension's own join and for the
 * system bar's (bar_ssid names the network the bar joined, when it did).
 */
int
kwl_system_network_done(
	struct kwl_server *server,
	unsigned request,
	int error,
	const char *bar_ssid)
{
	struct system_network_wait *wait;
	unsigned bar;

	/* Only a stage that sent the daemon a request waits for an answer. */
	wait = &system_state.wait;
	if (wait->stage != SYSTEM_NETWORK_REQUEST &&
	    wait->stage != SYSTEM_NETWORK_PROFILES &&
	    wait->stage != SYSTEM_NETWORK_JOINING) {
		/* The system bar's own join of a saved network was refused for its key: the saved key goes. */
		if (wait->stage == SYSTEM_NETWORK_IDLE && request == KL_BACKEND_NETWORK_REQUEST_JOIN && error == EACCES && bar_ssid != NULL && bar_ssid[0] != '\0')
			system_network_refused(server, bar_ssid);
		return 0;
	}
	if (request != wait->request)
		return 0;

	/* The extension's own join of a saved network was refused for its key: the saved key goes (nothing was staged, so the record says no key was saved before), and the refusal is its result. */
	if (wait->stage == SYSTEM_NETWORK_REQUEST && request == KL_BACKEND_NETWORK_REQUEST_JOIN && error == EACCES) {
		system_network_settle(server, error, 1U);
		return 1;
	}

	/* The daemon was told once more, after the join was settled or a key forgotten: the work ends with what it came to. */
	if (wait->stage == SYSTEM_NETWORK_PROFILES && wait->after) {
		if (error != 0)
			printf("KWL SYSTEM network profiles told again ssid=%s error=%d\n", wait->ssid, error);
		system_network_finish(server, wait->final);
		return 1;
	}

	/* The daemon has the saved networks: the network is joined next. */
	if (wait->stage == SYSTEM_NETWORK_PROFILES && error == 0) {
		system_network_step(server, KL_BACKEND_NETWORK_REQUEST_JOIN);
		return 1;
	}

	/* The daemon could not be told of a staged key: the store is put back, and the bar hears the failure. */
	if (wait->stage == SYSTEM_NETWORK_PROFILES && wait->staged) {
		system_network_settle(server, error, 0U);
		return 1;
	}

	/*
	 * The join of a key is answered: the key is kept if it worked and put
	 * back if not.  The join of a key the system bar saved is the bar's to
	 * follow (its failure text, its key field).
	 */
	if (wait->stage == SYSTEM_NETWORK_JOINING) {
		bar = wait->bar;
		system_network_settle(server, error, 1U);
		if (bar)
			return 0;
		return 1;
	}

	/* The request a client asked for, or the last step of its key, answered. */
	system_network_finish(server, error);

	/* Succeeded: the answer was the extension's. */
	return 1;
}

/*
 * Sends again the step of a saved key the system bar's request held up,
 * once the network daemon has answered a request (the daemon takes one at
 * a time); a step held up again waits for the next answer.
 */
void
kwl_system_network_free(
	struct kwl_server *server)
{
	/* Only a step held up waits for this. */
	if (system_state.wait.stage != SYSTEM_NETWORK_RETRY)
		return;

	/* The step, as it was asked. */
	system_network_step(server, system_state.wait.request);
}

/*
 * Asks sessiond again what was held up while another request waited for
 * its answer, now that an answer came (sessiond takes one at a time).
 */
void
kwl_system_session_free(
	struct kwl_server *server)
{
	/* What the user has enrolled, when it is still wanted. */
	system_enrolled_tick(server);
}

/*
 * Saves a key the system bar's key field took, on the network's thread,
 * then tells the daemon and joins the network as a client's save_key
 * does; the join's answer comes to network.c as its own, a failure before
 * it as kwl_network_key_failed.  Returns 0, EBUSY while other network work
 * of the extension waits, EINVAL, or ENODEV without the daemon's watch.
 */
int
kwl_system_bar_save_key(
	struct kwl_server *server,
	const char *ssid,
	const char *key)
{
	size_t ssid_length;
	size_t key_length;
	int error;

	/* A network and a key within their bounds. */
	ssid_length = strlen(ssid);
	key_length = strlen(key);
	if (ssid_length == 0U || ssid_length >= KL_BACKEND_NETWORK_SSID_MAX)
		return EINVAL;
	if (key_length < KL_BACKEND_NETWORK_KEY_MIN || key_length > KL_BACKEND_NETWORK_KEY_MAX)
		return EINVAL;

	/* The steps, as the bar's. */
	error = system_network_save_key(server, 0U, 0U, 0U, 1U, ssid, key);
	if (error != 0)
		return error;

	/* Succeeded: the key is saved and the network joined after it. */
	return 0;
}

/*
 * Asks the network's thread for the saved networks, which come to network.c
 * as kwl_network_saved (with the next reading of the details).
 */
void
kwl_system_bar_saved(
	struct kwl_server *server)
{
	/* The bar waits for the next reading. */
	system_state.details_bar = 1U;
	system_network_job_next(server);
}

/*
 * Takes a network object's asking for scans away when it goes (objects.c
 * calls it for every network object's destroy, its client's end included).
 */
void
kwl_system_network_gone(
	struct kwl_object *object)
{
	/* An object that asks no longer has the same end as one that never asked. */
	system_network_scanning(object, 0U);
}

/*
 * Tells whether an account's change was given and is not answered yet: the
 * thread that makes it waits for its tool, whose end the event loop leaves.
 */
int
kwl_system_account_running(
	void)
{
	/* One change at a time. */
	if (system_account_busy)
		return 1;

	/* None. */
	return 0;
}

/*
 * Waits for the threads' jobs at the compositor's end, before the backend
 * closes (the power's thread uses it).
 */
void
kwl_system_close(
	struct kwl_server *server)
{
	UNUSED_PARAMETER(server);

	/* The monitor's sampling, and the computer's reading under way let go (ws188-p002). */
	kwl_sysmon_close(server);
	kwl_machine_close(server);
	kwl_bluetooth_close(server);
	kwl_phone_close(server);
	kwl_media_library_close();
	kwl_audio_close(server);

	/* The readings under way ended with the device I/O thread, before (io.c). */
	system_state.details_reading = 0U;
	system_state.power_reading = 0U;

	/* Nothing waits any more, and no key stays in memory. */
	system_wipe(system_state.wait.key, sizeof(system_state.wait.key));
	system_wipe(system_state.wait.undo.key, sizeof(system_state.wait.undo.key));
	memset(&system_state.wait, 0, sizeof(system_state.wait));
	system_state.details_count = 0U;
	system_state.details_bar = 0U;
}

/* Carries out a request of the manager: it goes, or it makes one of its objects. */
static int
system_manager_request(
	struct kwl_object *manager,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_object *created;
	enum kwl_kind kind;
	uint32_t id;
	int error;

	/* The manager goes. */
	if (opcode == KL_SYSTEM_MANAGER_DESTROY) {
		if (size != 0U)
			return EPROTO;
		kwl_object_destroy(manager);
		return 0;
	}

	/* The monitor is sysmon.c's, since version 2 (WS134 p012). */
	if (opcode == KL_SYSTEM_MANAGER_GET_MONITOR) {
		if (manager->version < 2U)
			return EPROTO;
		error = kwl_sysmon_create(manager, bytes, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* The notifications are notify-shell.c's, since version 13 (ws156-p002). */
	if (opcode == KL_SYSTEM_MANAGER_GET_NOTIFY) {
		if (manager->version < KL_SYSTEM_SINCE_NOTIFY)
			return EPROTO;
		error = kwl_notify_create(manager, bytes, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* The arrivals of mail are mail-shell.c's, since version 15 (ws169-p002). */
	if (opcode == KL_SYSTEM_MANAGER_GET_MAIL) {
		if (manager->version < KL_SYSTEM_SINCE_MAIL)
			return EPROTO;
		error = kwl_mail_create(manager, bytes, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* The phone is phone-shell.c's, since version 16 (ws170-p004). */
	if (opcode == KL_SYSTEM_MANAGER_GET_PHONE) {
		if (manager->version < KL_SYSTEM_SINCE_PHONE)
			return EPROTO;
		error = kwl_phone_create(manager, bytes, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* The printers are printers-shell.c's, since version 17 (ws145-p003). */
	if (opcode == KL_SYSTEM_MANAGER_GET_PRINTERS) {
		if (manager->version < KL_SYSTEM_SINCE_PRINTERS)
			return EPROTO;
		error = kwl_printers_create(manager, bytes, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* The displays are displays-shell.c's, since version 18 (ws113-p005). */
	if (opcode == KL_SYSTEM_MANAGER_GET_DISPLAYS) {
		if (manager->version < KL_SYSTEM_SINCE_DISPLAYS)
			return EPROTO;
		error = kwl_displays_create(manager, bytes, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* The computer is machine-shell.c's, since version 21 (ws188-p002). */
	if (opcode == KL_SYSTEM_MANAGER_GET_MACHINE) {
		if (manager->version < KL_SYSTEM_SINCE_MACHINE)
			return EPROTO;
		error = kwl_machine_create(manager, bytes, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* Bluetooth is bluetooth-shell.c's, since version 23 (ws143-p006). */
	if (opcode == KL_SYSTEM_MANAGER_GET_BLUETOOTH) {
		if (manager->version < KL_SYSTEM_SINCE_BLUETOOTH)
			return EPROTO;
		error = kwl_bluetooth_create(manager, bytes, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* Media operations are served by the asynchronous CLI backend. */
	if (opcode == KL_SYSTEM_MANAGER_GET_MEDIA) {
		if (manager->version < KL_SYSTEM_SINCE_MEDIA || manager->client->server->greeter)
			return EPROTO;
		error = kwl_media_library_create(manager, bytes, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* The admin actions are admin-ask.c's, since version 37, not on the login screen. */
	if (opcode == KL_SYSTEM_MANAGER_GET_ADMIN) {
		if (manager->version < KL_SYSTEM_SINCE_ADMIN || manager->client->server->greeter)
			return EPROTO;
		error = kwl_admin_create(manager, bytes, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* The settings are settings.c's. */
	if (opcode == KL_SYSTEM_MANAGER_GET_SETTINGS) {
		error = kwl_settings_request(manager, opcode, bytes, size);
		if (error != 0)
			return error;
		return 0;
	}

	/* Which object the request makes. */
	switch (opcode) {
	case KL_SYSTEM_MANAGER_GET_NETWORK:
		kind = KWL_SYSTEM_NETWORK;
		break;
	case KL_SYSTEM_MANAGER_GET_AUDIO:
		kind = KWL_SYSTEM_AUDIO;
		break;
	case KL_SYSTEM_MANAGER_GET_POWER:
		kind = KWL_SYSTEM_POWER;
		break;
	case KL_SYSTEM_MANAGER_GET_DEVICES:
		kind = KWL_SYSTEM_DEVICES;
		break;
	case KL_SYSTEM_MANAGER_GET_ACCOUNT:
		/* Since version 4 (ws160-p002). */
		if (manager->version < 4U)
			return EPROTO;
		kind = KWL_SYSTEM_ACCOUNT;
		break;
	case KL_SYSTEM_MANAGER_GET_SHARING:
		/* Since version 7 (ws089-p025). */
		if (manager->version < KL_SYSTEM_SINCE_SHARING)
			return EPROTO;
		kind = KWL_SYSTEM_SHARING;
		break;
	default:
		return EPROTO;
	}

	/* The object, under the ID the client chose. */
	if (size != 4U)
		return EPROTO;
	id = system_word(bytes, 0U);
	created = kwl_create(manager->client, id, kind, manager->version);
	if (created == NULL)
		return EPROTO;
	printf("KWL SYSTEM object client=%llu get=%u id=%u\n", (unsigned long long)manager->client->number, (unsigned)opcode, id);

	/* Its first state and a done. */
	switch (kind) {
	case KWL_SYSTEM_NETWORK:
		system_network_snapshot(created);
		break;
	case KWL_SYSTEM_AUDIO:
		system_audio_state(created);
		system_done(created, KL_SYSTEM_AUDIO_EVENT_DONE);
		break;
	case KWL_SYSTEM_POWER:
		/* Before the first read ends there is no state yet: the read's end tells it, with its done. */
		if (!system_state.power_read)
			break;
		system_power_state(created);
		system_done(created, KL_SYSTEM_POWER_EVENT_DONE);
		break;
	case KWL_SYSTEM_ACCOUNT:
		/* What the user has enrolled, when known (no done), and asked again for it. */
		system_account_enrolled(created);
		system_state.enrolled_wanted = 1U;
		break;
	case KWL_SYSTEM_SHARING:
		/* The state last known, then read again (its answer comes to every object). */
		system_sharing_state(created);
		system_sharing_rdp_state(created);
		system_done(created, KL_SYSTEM_SHARING_EVENT_DONE);
		(void)kl_backend_sharing_request(manager->client->server->backend, KL_BACKEND_SHARING_STATUS);
		break;
	default:
		system_devices_state(created);
		system_done(created, KL_SYSTEM_DEVICES_EVENT_DONE);
		break;
	}

	/* The power is read again, by its thread, for the new object (a change comes as its state and a done). */
	if (kind == KWL_SYSTEM_POWER && system_state.power_read)
		system_power_read(manager->client->server);

	/* Succeeded: the object is the client's. */
	return 0;
}

/*
 * Takes sessiond's answer to a Remote Login request (handoff.c,
 * ws089-p025): every sharing object hears the state, and the object that
 * asked its result.
 */
void
kwl_system_sharing_answer(
	struct kwl_server *server,
	int error)
{
	struct kwl_client *client;
	struct kwl_object *object;
	struct system_devices_wait *wait;

	/* Every sharing object, the state and a done. */
	printf("KWL SYSTEM sharing answer error=%d\n", error);
	system_tell(server, KWL_SYSTEM_SHARING, system_sharing_state, KL_SYSTEM_SHARING_EVENT_DONE);

	/* The result of the request that waited. */
	if (!system_state.sharing_waiting)
		return;
	wait = &system_state.sharing;
	system_state.sharing_waiting = 0U;
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->number != wait->client || client->fatal)
			continue;
		object = kwl_find(client, wait->object);
		if (object == NULL || object->dead || object->kind != KWL_SYSTEM_SHARING)
			return;
		system_result(object, KL_SYSTEM_SHARING_EVENT_RESULT, wait->number, system_result_of(error));
		return;
	}
}

/*
 * Takes sessiond's answer to a Remote Desktop service or user request.
 */
void
kwl_system_sharing_rdp_answer(
	struct kwl_server *server,
	int error)
{
	struct kwl_client *client;
	struct kwl_object *object;
	struct system_devices_wait *wait;

	if (system_state.rdp_query_chain) {
		system_state.rdp_query_chain = 0U;
		if (kl_backend_sharing_request(server->backend, KL_BACKEND_SHARING_RDP_USER_STATUS) == 0)
			return;
	}

	system_tell(server, KWL_SYSTEM_SHARING, system_sharing_rdp_state, KL_SYSTEM_SHARING_EVENT_DONE);

	if (!system_state.sharing_waiting)
		return;
	wait = &system_state.sharing;
	system_state.sharing_waiting = 0U;
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->number != wait->client || client->fatal)
			continue;
		object = kwl_find(client, wait->object);
		if (object == NULL || object->dead || object->kind != KWL_SYSTEM_SHARING)
			return;
		system_result(object, KL_SYSTEM_SHARING_EVENT_RESULT, wait->number, system_result_of(error));
		return;
	}
}

/*
 * Takes sessiond's answer to a PIN's change (handoff.c, ws172-p002): the
 * asking object hears a refusal's word and the result, and what is
 * enrolled is asked again.  Returns 1 when a change waited, 0 when not.
 */
int
kwl_system_pin_answer(
	struct kwl_server *server,
	int error)
{
	struct kwl_client *client;
	struct kwl_object *object;
	struct system_devices_wait *wait;
	unsigned char payload[128];
	char enrolled_name[KL_BACKEND_KEY_NAME];
	const char *reason;
	size_t offset;
	unsigned enrolled_kind;
	unsigned kind;

	/* Only a change that waits takes it. */
	if (!system_state.pin_waiting)
		return 0;
	wait = &system_state.pin;
	system_state.pin_waiting = 0U;
	reason = kl_backend_session_reason(server->backend);
	printf("KWL SYSTEM account pin answer=%d reason=%s key=%u kind=%u\n", error, reason, system_state.pin_key, system_state.pin_kind);
	system_state.pin_key = 0U;
	kind = system_state.pin_kind;
	system_state.pin_kind = SYSTEM_PIN_CHANGE;

	/* What is enrolled may have changed. */
	system_state.enrolled_wanted = 1U;

	/* The result of the request that waited, when its client and object are still there. */
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->number != wait->client || client->fatal)
			continue;
		object = kwl_find(client, wait->object);
		if (object == NULL || object->dead || object->kind != KWL_SYSTEM_ACCOUNT)
			return 1;

		/* A key's operation: how many registrations a reset removed (ws199-p001). */
		if (kind == SYSTEM_PIN_KEYOP && error == 0 && object->version >= KL_SYSTEM_SINCE_KEY_OPS) {
			offset = system_put_word(payload, 0U, wait->number);
			offset = system_put_word(payload, offset, kl_backend_session_key_removed(server->backend));
			(void)kwl_emit(object->client, object->id, KL_SYSTEM_ACCOUNT_EVENT_REMOVED, payload, offset);
		}

		/* A key's registration: transport kind and product name when reported by the backend. */
		if (kind == SYSTEM_PIN_ADD_KEY && error == 0 && object->version >= KL_SYSTEM_SINCE_KEY_ADDED) {
			enrolled_kind = 0U;
			enrolled_name[0] = '\0';
			if (kl_backend_session_key_enrolled(server->backend, &enrolled_kind, enrolled_name, sizeof(enrolled_name))) {
				offset = system_put_word(payload, 0U, wait->number);
				offset = system_put_word(payload, offset, enrolled_kind);
				offset = system_put_string(payload, offset, enrolled_name);
				(void)kwl_emit(object->client, object->id, KL_SYSTEM_ACCOUNT_EVENT_ADDED, payload, offset);
			}
		}

		/* A refusal's word first, then the result. */
		if (error != 0 && reason[0] != '\0' && object->version >= KL_SYSTEM_SINCE_ADMINISTER) {
			offset = system_put_word(payload, 0U, wait->number);
			offset = system_put_string(payload, offset, reason);
			(void)kwl_emit(object->client, object->id, KL_SYSTEM_ACCOUNT_EVENT_REFUSED, payload, offset);
		}

		/* The result. */
		system_result(object, KL_SYSTEM_ACCOUNT_EVENT_RESULT, wait->number, system_result_of(error));
		return 1;
	}

	/* The client went: the answer was the PIN's all the same. */
	return 1;
}

/*
 * Takes a security key's touch while a key's addition waits (handoff.c,
 * ws172-p003): the asking object hears touch.  Returns 1 when an addition
 * waits, 0 when not (the login or lock screen's then).
 */
int
kwl_system_key_touch(
	struct kwl_server *server)
{
	struct kwl_client *client;
	struct kwl_object *object;
	struct system_devices_wait *wait;
	uint32_t word;

	/* Only a key's change that waits takes it. */
	if (!system_state.pin_waiting || !system_state.pin_key)
		return 0;
	wait = &system_state.pin;
	printf("KWL SYSTEM account key touch number=%u\n", wait->number);

	/* The asking object, when its client and it are still there. */
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->number != wait->client || client->fatal)
			continue;
		object = kwl_find(client, wait->object);
		if (object == NULL || object->dead || object->kind != KWL_SYSTEM_ACCOUNT || object->version < KL_SYSTEM_SINCE_KEYS)
			return 1;
		word = wait->number;
		(void)kwl_emit(object->client, object->id, KL_SYSTEM_ACCOUNT_EVENT_TOUCH, &word, sizeof(word));
		return 1;
	}

	/* The client went: the touch was the addition's all the same. */
	return 1;
}

/*
 * Takes sessiond's answer to KEYINFO (handoff.c, ws199-p001): the asking
 * object hears key_info, then the result.
 */
void
kwl_system_key_info_answer(
	struct kwl_server *server,
	int error)
{
	struct kl_backend_key_info info;
	struct kwl_object *object;
	unsigned char payload[KL_BACKEND_KEY_NAME + 64U];
	uint32_t number;
	size_t offset;

	/* Only a KEYINFO that waits. */
	if (!system_state.pin_waiting || system_state.pin_kind != SYSTEM_PIN_KEYINFO) {
		printf("KWL SYSTEM key info answer=%d unasked\n", error);
		return;
	}

	/* Answered now. */
	system_state.pin_waiting = 0U;
	system_state.pin_kind = SYSTEM_PIN_CHANGE;
	number = system_state.pin.number;
	kl_backend_session_key_info_get(server->backend, &info);
	printf("KWL SYSTEM key info answer=%d count=%u pin=%u retries=%u min=%u\n", error, info.count, info.pin, info.retries, info.min);

	/* The asking object, when it is still there: what the keys are, then the result. */
	object = system_pin_object(server, KL_SYSTEM_SINCE_KEY_OPS);
	if (object == NULL)
		return;
	if (error == 0) {
		offset = system_put_word(payload, 0U, number);
		offset = system_put_word(payload, offset, info.count);
		offset = system_put_string(payload, offset, info.name);
		offset = system_put_word(payload, offset, info.pin);
		offset = system_put_word(payload, offset, info.retries);
		offset = system_put_word(payload, offset, info.min);
		(void)kwl_emit(object->client, object->id, KL_SYSTEM_ACCOUNT_EVENT_KEY_INFO, payload, offset);
	}

	/* The result. */
	system_result(object, KL_SYSTEM_ACCOUNT_EVENT_RESULT, number, system_result_of(error));
}

/*
 * Takes sessiond's word that a key's reset waits for the key to be
 * plugged in again (handoff.c, ws199-p001): the asking object hears
 * replug.  Returns 1 when a key's operation waits.
 */
int
kwl_system_key_replug(
	struct kwl_server *server)
{
	struct kwl_object *object;
	uint32_t word;

	/* Only a key's operation that waits. */
	if (!system_state.pin_waiting || system_state.pin_kind != SYSTEM_PIN_KEYOP)
		return 0;
	printf("KWL SYSTEM account key replug number=%u\n", system_state.pin.number);

	/* The asking object, when it is still there. */
	object = system_pin_object(server, KL_SYSTEM_SINCE_KEY_OPS);
	if (object == NULL)
		return 1;
	word = system_state.pin.number;
	(void)kwl_emit(object->client, object->id, KL_SYSTEM_ACCOUNT_EVENT_REPLUG, &word, sizeof(word));
	return 1;
}

/*
 * A security key came or went, or the screen was unlocked (ws199-p001):
 * every account object of version 25 hears keys_changed.
 */
void
kwl_system_keys_changed(
	struct kwl_server *server)
{
	struct kwl_client *client;
	struct kwl_object *object;

	/* Each account object of every client that is not ending. */
	printf("KWL SYSTEM keys changed\n");
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->fatal)
			continue;
		for (object = client->objects; object != NULL; object = object->next) {
			if (object->kind != KWL_SYSTEM_ACCOUNT || object->dead || object->version < KL_SYSTEM_SINCE_KEY_OPS)
				continue;
			(void)kwl_emit(object->client, object->id, KL_SYSTEM_ACCOUNT_EVENT_KEYS_CHANGED, NULL, 0U);
		}
	}
}

/*
 * Stops a security key's change or operation of Settings under way before
 * the screen locks or the machine sleeps (ws199-p001 section 4.7, review-2
 * N5): sessiond is told CANCEL, and the answer comes as usual.
 */
void
kwl_system_keys_cancel(
	struct kwl_server *server,
	const char *why)
{
	int error;

	/* Only a key's change or operation that waits for the user. */
	if (!system_state.pin_waiting || (!system_state.pin_key && system_state.pin_kind != SYSTEM_PIN_KEYINFO))
		return;

	/* Cancelled. */
	error = kl_backend_session_cancel(server->backend);
	printf("KWL SYSTEM key cancel why=%s error=%d\n", why, error);
}

/* The backend's keys_changed (ws199-p001): the account objects hear it, and the login or lock screen (greeter.c). */
void
kwl_backend_keys_changed(
	void *data)
{
	/* The compositor the backend was opened for. */
	kwl_system_keys_changed(data);
	kwl_greeter_keys_changed(data);
	kwl_key_ask_keys_changed(data);
}

/*
 * Takes the session manager's word about the change of the PIN under way
 * (the backend's session_change): the compositor's dialog has every word,
 * and the program that asked hears the end.  A change made is told on the
 * screen too, whoever asked for it.
 */
void
kwl_backend_session_change(
	void *data,
	const struct kl_backend_change_answer *answer)
{
	struct kwl_server *server;
	struct kwl_object *object;
	unsigned char payload[128];
	const char *title;
	size_t offset;
	uint32_t number;
	int error;

	/* The dialog first: it asks, goes on or closes. */
	server = data;
	kwl_confirm_ask_take(server, answer);

	/* A question is the dialog's alone; only the end is the program's. */
	if (answer->kind != KL_BACKEND_CHANGE_DONE && answer->kind != KL_BACKEND_CHANGE_FAILED)
		return;
	if (!system_state.change_waiting)
		return;
	system_state.change_waiting = 0U;
	number = system_state.change.number;
	error = 0;
	if (answer->kind == KL_BACKEND_CHANGE_FAILED)
		error = answer->error;
	printf("KWL SYSTEM account change end number=%u what=%u error=%d reason=%s\n", number, system_state.change_what, error, answer->reason);

	/* What the user signs in with may have changed. */
	system_state.enrolled_wanted = 1U;

	/* The program's answer, when its object is still there: a refusal's word first, then the result. */
	object = system_change_object(server);
	if (object != NULL) {
		if (error == EACCES && answer->reason[0] != '\0') {
			offset = system_put_word(payload, 0U, number);
			offset = system_put_string(payload, offset, answer->reason);
			(void)kwl_emit(object->client, object->id, KL_SYSTEM_ACCOUNT_EVENT_REFUSED, payload, offset);
		}

		/* The result. */
		system_result(object, KL_SYSTEM_ACCOUNT_EVENT_RESULT, number, system_result_of(error));
	}

	/* A changed PIN is told the person at the screen, and stays in the list of notices; a Secure PIN by its own name. */
	if (answer->kind == KL_BACKEND_CHANGE_DONE) {
		title = kl_tr("The PIN was set");
		if (system_state.change_what == KL_SYSTEM_CHANGE_SET_SECURE_PIN || system_state.change_what == KL_SYSTEM_CHANGE_RENEW_SECURE_PIN)
			title = kl_tr("The Secure PIN was set");
		(void)kwl_notify_system_post(server, title, kl_tr("If this was not you, look at Sign-in in Settings."), 0U, SYSTEM_SIGN_IN_PAGE);
	}
}

/* Finds the object that asked the change of the PIN that waits; NULL when it or its client went. */
static struct kwl_object *
system_change_object(
	struct kwl_server *server)
{
	struct kwl_client *client;
	struct kwl_object *object;
	struct system_devices_wait *wait;

	/* The asking client, then its object. */
	wait = &system_state.change;
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->number != wait->client || client->fatal)
			continue;
		object = kwl_find(client, wait->object);
		if (object == NULL || object->dead || object->kind != KWL_SYSTEM_ACCOUNT)
			return NULL;
		return object;
	}

	/* Gone. */
	return NULL;
}

/* Finds the object that asked the change that waits, of at least version; NULL when it or its client went. */
static struct kwl_object *
system_pin_object(
	struct kwl_server *server,
	unsigned version)
{
	struct kwl_client *client;
	struct kwl_object *object;
	struct system_devices_wait *wait;

	/* The asking client, then its object. */
	wait = &system_state.pin;
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->number != wait->client || client->fatal)
			continue;
		object = kwl_find(client, wait->object);
		if (object == NULL || object->dead || object->kind != KWL_SYSTEM_ACCOUNT || object->version < version)
			return NULL;
		return object;
	}

	/* Gone. */
	return NULL;
}

/*
 * Takes sessiond's answer to ENROLLED (handoff.c, ws172-p002): every
 * account object hears what the user has enrolled.
 */
void
kwl_system_enrolled_answer(
	struct kwl_server *server,
	int error)
{
	struct kwl_client *client;
	struct kwl_object *object;
	size_t listed;
	unsigned pin;
	unsigned keys;

	/* The answer came; a failed one is asked again later. */
	system_state.enrolled_asked = 0U;
	if (error != 0) {
		printf("KWL SYSTEM enrolled error=%d\n", error);
		return;
	}

	/* Known now. */
	kl_backend_session_enrolled_get(server->backend, &pin, &keys);
	listed = kl_backend_session_keys_get(server->backend, system_state.enrolled_list, KL_BACKEND_KEYS_MAX);
	if (listed > KL_BACKEND_KEYS_MAX)
		listed = KL_BACKEND_KEYS_MAX;
	system_state.enrolled_known = 1U;
	system_state.enrolled_pin = pin;
	system_state.enrolled_keys = keys;
	system_state.enrolled_list_count = listed;
	kl_backend_session_options_get(server->backend, &system_state.enrolled_key_pin, &system_state.enrolled_key_touch);
	system_state.enrolled_methods = kl_backend_session_methods_get(server->backend);
	printf("KWL SYSTEM enrolled pin=%u keys=%u listed=%lu\n", pin, keys, (unsigned long)listed);

	/* Each account object of every client that is not ending. */
	for (client = server->clients;
	     client != NULL;
	     client = client->next) {
		if (client->fatal)
			continue;
		for (object = client->objects;
		     object != NULL;
		     object = object->next) {
			if (object->kind != KWL_SYSTEM_ACCOUNT || object->dead)
				continue;
			system_account_enrolled(object);
		}
	}
}

/* Carries out a request of a sharing object. */
static int
system_sharing_request(
	struct kwl_object *object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	uint32_t number;
	uint32_t on;
	unsigned action;
	char *password;
	size_t next;
	int is_add_user;
	int is_rdp_query;
	int error;

	/* The object goes. */
	if (opcode == KL_SYSTEM_SHARING_DESTROY) {
		if (size != 0U)
			return EPROTO;
		kwl_object_destroy(object);
		return 0;
	}

	is_add_user = 0;
	is_rdp_query = 0;
	password = NULL;
	action = 0U;
	if (opcode == KL_SYSTEM_SHARING_SET_SSH && size == 8U) {
		on = system_word(bytes, 4U);
		action = KL_BACKEND_SHARING_OFF;
		if (on != 0U)
			action = KL_BACKEND_SHARING_ON;
	} else if (opcode == KL_SYSTEM_SHARING_QUERY && size == 4U) {
		action = KL_BACKEND_SHARING_STATUS;
	} else if (opcode == KL_SYSTEM_SHARING_SET_RDP && size == 8U) {
		on = system_word(bytes, 4U);
		action = KL_BACKEND_SHARING_RDP_OFF;
		if (on != 0U)
			action = KL_BACKEND_SHARING_RDP_ON;
	} else if (opcode == KL_SYSTEM_SHARING_QUERY_RDP && size == 4U) {
		action = KL_BACKEND_SHARING_RDP_STATUS;
		is_rdp_query = 1;
	} else if (opcode == KL_SYSTEM_SHARING_ADD_RDP_USER) {
		if (size < 8U || system_read_string(bytes, size, 4U, &password, &next) != 0 || next != size)
			return EPROTO;
		is_add_user = 1;
	} else {
		return EPROTO;
	}

	/* The request's number. */
	number = system_word(bytes, 0U);

	/* One at a time: another one waiting is busy. */
	if (system_state.sharing_waiting) {
		if (password != NULL) {
			memset(password, 0, strlen(password));
			free(password);
		}
		system_result(object, KL_SYSTEM_SHARING_EVENT_RESULT, number, KL_SYSTEM_RESULT_BUSY);
		return 0;
	}

	/* Asked of sessiond; the answer comes through kwl_system_sharing_answer or kwl_system_sharing_rdp_answer. */
	if (is_add_user) {
		error = kl_backend_sharing_rdp_add_user(object->client->server->backend, password);
		memset(password, 0, strlen(password));
		free(password);
	} else {
		error = kl_backend_sharing_request(object->client->server->backend, action);
	}
	printf("KWL SYSTEM sharing client=%llu opcode=%u error=%d\n", (unsigned long long)object->client->number, opcode, error);
	if (error != 0) {
		system_result(object, KL_SYSTEM_SHARING_EVENT_RESULT, number, system_result_of(error));
		return 0;
	}

	/* Its result waits for the answer. */
	system_state.sharing.client = object->client->number;
	system_state.sharing.object = object->id;
	system_state.sharing.number = number;
	system_state.sharing_waiting = 1U;
	system_state.rdp_query_chain = is_rdp_query ? 1U : 0U;

	/* Succeeded: the result comes with the answer. */
	return 0;
}

/* Tells a sharing object Remote Login's state (without its done). */
static void
system_sharing_state(
	struct kwl_object *object)
{
	struct kl_backend_sharing sharing;
	unsigned char payload[SYSTEM_EVENT_MAX];
	size_t offset;

	/* The state the backend keeps. */
	kl_backend_sharing_get(object->client->server->backend, &sharing);

	/* available, enabled, running, port, allowed, fingerprint. */
	offset = system_put_word(payload, 0U, sharing.available);
	offset = system_put_word(payload, offset, sharing.enabled);
	offset = system_put_word(payload, offset, sharing.running);
	offset = system_put_word(payload, offset, sharing.port);
	offset = system_put_word(payload, offset, sharing.allowed);
	offset = system_put_string(payload, offset, sharing.fingerprint);
	(void)kwl_emit(object->client, object->id, KL_SYSTEM_SHARING_EVENT_STATE, payload, offset);
}

/* Tells a sharing object Remote Desktop's state (without its done). */
static void
system_sharing_rdp_state(
	struct kwl_object *object)
{
	struct kl_backend_rdp rdp;
	unsigned char payload[SYSTEM_EVENT_MAX];
	size_t offset;

	kl_backend_sharing_get_rdp(object->client->server->backend, &rdp);

	offset = system_put_word(payload, 0U, rdp.available);
	offset = system_put_word(payload, offset, rdp.enabled);
	offset = system_put_word(payload, offset, rdp.running);
	offset = system_put_word(payload, offset, rdp.port);
	offset = system_put_word(payload, offset, rdp.allowed);
	offset = system_put_word(payload, offset, rdp.user_registered);
	(void)kwl_emit(object->client, object->id, KL_SYSTEM_SHARING_EVENT_RDP_STATE, payload, offset);
}

/* Carries out a request of a network object. */
static int
system_network_request(
	struct kwl_object *object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	struct system_network_wait *wait;
	uint32_t number;
	uint32_t applied;
	uint32_t what;
	char *ssid;
	char *key;
	size_t next;
	size_t end;
	int error;

	/* The object goes; work it waits for goes on without it. */
	if (opcode == KL_SYSTEM_NETWORK_DESTROY) {
		if (size != 0U)
			return EPROTO;
		wait = &system_state.wait;
		if (wait->stage != SYSTEM_NETWORK_IDLE && !wait->bar && wait->client == object->client->number && wait->object == object->id)
			wait->object = 0U;
		kwl_object_destroy(object);
		return 0;
	}

	/* Scans asked for or no longer (since version 3): the on alone, and no answer. */
	if (opcode == KL_SYSTEM_NETWORK_SET_SCANNING) {
		if (object->version < 3U || size != 4U)
			return EPROTO;
		system_network_scanning(object, system_word(bytes, 0U));
		return 0;
	}

	/* A wired interface's configuration (since version 6, ws089-p022). */
	if (opcode == KL_SYSTEM_NETWORK_CONFIGURE_WIRED) {
		if (object->version < KL_SYSTEM_NETWORK_SINCE_WIRED)
			return EPROTO;
		error = system_network_wired(object, bytes, size);
		return error;
	}

	/* The details: the request's number alone. */
	if (opcode == KL_SYSTEM_NETWORK_QUERY_DETAILS) {
		if (size != 4U)
			return EPROTO;
		number = system_word(bytes, 0U);
		applied = system_network_details(object, number);
		if (applied != KL_SYSTEM_RESULT_OK)
			system_result(object, KL_SYSTEM_NETWORK_EVENT_RESULT, number, applied);
		return 0;
	}

	/* A request of the daemon's: its number, what, and the network. */
	if (opcode == KL_SYSTEM_NETWORK_REQUEST) {
		if (size < 8U)
			return EPROTO;
		number = system_word(bytes, 0U);
		what = system_word(bytes, 4U);
		error = system_read_string(bytes, size, 8U, &ssid, &end);
		if (error != 0)
			return EPROTO;
		if (end != size) {
			free(ssid);
			return EPROTO;
		}

		/* Sent, or answered at once when it cannot be. */
		applied = system_network_send(object, number, what, ssid);
		free(ssid);
		if (applied != KL_SYSTEM_RESULT_OK)
			system_result(object, KL_SYSTEM_NETWORK_EVENT_RESULT, number, applied);
		return 0;
	}

	/* A key saved: its number, the network and the key. */
	if (opcode != KL_SYSTEM_NETWORK_SAVE_KEY || size < 4U)
		return EPROTO;
	number = system_word(bytes, 0U);
	error = system_read_string(bytes, size, 4U, &ssid, &next);
	if (error != 0)
		return EPROTO;
	error = system_read_string(bytes, size, next, &key, &end);
	if (error != 0) {
		free(ssid);
		return EPROTO;
	}

	/* The key is wiped from the copy as soon as it is handed on. */
	if (end != size) {
		system_wipe(key, strlen(key));
		free(key);
		free(ssid);
		return EPROTO;
	}

	/* Started, or answered at once when it cannot be. */
	error = system_network_save_key(object->client->server, object->client->number, object->id, number, 0U, ssid, key);
	system_wipe(key, strlen(key));
	free(key);
	free(ssid);
	if (error != 0)
		system_result(object, KL_SYSTEM_NETWORK_EVENT_RESULT, number, system_network_result_of(error));

	/* Succeeded: the request is answered now, or when it finishes. */
	return 0;
}

/*
 * Records whether a network object asks for scans (any value but 0 is on);
 * a change counts it in network.c's holders, or out of them.
 */
static void
system_network_scanning(
	struct kwl_object *object,
	uint32_t on)
{
	unsigned asked;
	int armed;

	/* The object's asking, as 1 or 0; an asking holds for a minute from now. */
	asked = 0U;
	if (on != 0U) {
		asked = 1U;
		object->network_scanning_until = kwl_milliseconds() + SYSTEM_SCAN_MS;
	}

	/* An asking ends on the timer unless it is asked again (the timer waits for the earliest end). */
	armed = kwl_timer_armed(&system_scan_timer);
	if (asked && !armed) {
		if (system_scan_timer.fire == NULL)
			kwl_timer_init(&system_scan_timer, "system-scan", system_scan_fired);
		kwl_timer_set(object->client->server, &system_scan_timer, object->network_scanning_until);
	}

	/* No change: an object is counted once however often it asks. */
	if (asked == object->network_scanning)
		return;

	/*
	 * network_scanning marks the object as one of network.c's holders: the
	 * radios are kept scanning while any holder is there.
	 */
	object->network_scanning = asked;
	kwl_network_scan_hold(asked);
	printf("KWL SYSTEM scanning client=%llu id=%u on=%u\n", (unsigned long long)object->client->number, object->id, asked);
}

/*
 * Lets go of each network object's asking for scans that was not asked
 * again within its minute, and arms the timer for the earliest end left.
 */
static void
system_scanning_expire(
	struct kwl_server *server)
{
	struct kwl_client *client;
	struct kwl_object *object;
	uint64_t earliest;
	uint64_t now;

	/* The time once for the whole walk; no end found yet. */
	now = kwl_milliseconds();
	earliest = UINT64_MAX;

	/* Every live network object that asks, of every client. */
	for (client = server->clients; client != NULL; client = client->next) {
		for (object = client->objects; object != NULL; object = object->next) {
			if (object->kind != KWL_SYSTEM_NETWORK || object->dead)
				continue;
			if (object->network_scanning == 0U)
				continue;
			if (now < object->network_scanning_until) {
				if (object->network_scanning_until < earliest)
					earliest = object->network_scanning_until;
				continue;
			}

			/* Its minute ran out without its asking again. */
			printf("KWL SYSTEM scanning expired client=%llu id=%u\n", (unsigned long long)client->number, object->id);
			system_network_scanning(object, 0U);
		}
	}

	/* The timer waits for the earliest end left, or for none. */
	kwl_timer_set(server, &system_scan_timer, earliest);
}

/* Lets the askings for scans whose minute ran out go (the timer of the earliest end fired). */
static void
system_scan_fired(
	void *context,
	struct kwl_timer *timer)
{
	UNUSED_PARAMETER(timer);

	/* The askings that ran out go; the timer waits for the next end. */
	system_scanning_expire(context);
}

/* Carries out a request of a sound object. */
static int
system_audio_request(
	struct kwl_object *object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	uint32_t number;
	uint32_t left;
	uint32_t right;
	uint32_t muted;
	int error;

	/* The object goes. */
	if (opcode == KL_SYSTEM_AUDIO_DESTROY) {
		if (size != 0U)
			return EPROTO;
		kwl_object_destroy(object);
		return 0;
	}

	/* The feedback sound, at the device volume. */
	if (opcode == KL_SYSTEM_AUDIO_FEEDBACK) {
		if (size != 4U)
			return EPROTO;
		number = system_word(bytes, 0U);
		error = kwl_volume_feedback();
		system_result(object, KL_SYSTEM_AUDIO_EVENT_RESULT, number, system_result_of(error));
		return 0;
	}

	/* Set active media output and input endpoints (since version 2). */
	if (opcode == KL_SYSTEM_AUDIO_SET_ROUTE) {
		uint32_t output_id;
		uint32_t input_id;

		if (size != 12U)
			return EPROTO;
		number = system_word(bytes, 0U);
		output_id = system_word(bytes, 4U);
		input_id = system_word(bytes, 8U);
		error = kwl_volume_request_route(object->client->server, output_id, input_id);
		system_result(object, KL_SYSTEM_AUDIO_EVENT_RESULT, number, system_result_of(error));
		return 0;
	}

	/* Set active /dev/dspN hardware format (since version 3). */
	if (opcode == KL_SYSTEM_AUDIO_SET_FORMAT) {
		uint32_t format;
		uint32_t channels;
		uint32_t rate;

		if (size != 16U)
			return EPROTO;
		number = system_word(bytes, 0U);
		format = system_word(bytes, 4U);
		channels = system_word(bytes, 8U);
		rate = system_word(bytes, 12U);
		error = kwl_volume_request_format(object->client->server, format, channels, rate);
		system_result(object, KL_SYSTEM_AUDIO_EVENT_RESULT, number, system_result_of(error));
		return 0;
	}

	/* A volume: its number, both channels and the mute. */
	if (opcode != KL_SYSTEM_AUDIO_SET_VOLUME || size != 16U)
		return EPROTO;
	number = system_word(bytes, 0U);
	left = system_word(bytes, 4U);
	right = system_word(bytes, 8U);
	muted = system_word(bytes, 12U);
	if (left > 100U || right > 100U || muted > 1U) {
		system_result(object, KL_SYSTEM_AUDIO_EVENT_RESULT, number, KL_SYSTEM_RESULT_INVALID);
		return 0;
	}

	/* Shown in the system bar and sent to the sound service (its report comes back as the state). */
	error = kwl_volume_request_channels(object->client->server, left, right, muted);
	system_result(object, KL_SYSTEM_AUDIO_EVENT_RESULT, number, system_result_of(error));

	/* Succeeded: the request is answered. */
	return 0;
}

/* Carries out a request of a power object. */
static int
system_power_request(
	struct kwl_object *object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	uint32_t number;
	uint32_t action;
	int answers;
	int error;

	/* The object goes. */
	if (opcode == KL_SYSTEM_POWER_DESTROY) {
		if (size != 0U)
			return EPROTO;
		kwl_object_destroy(object);
		return 0;
	}

	/* An action: its number and which. */
	if (opcode != KL_SYSTEM_POWER_ACTION || size != 8U)
		return EPROTO;
	number = system_word(bytes, 0U);
	action = system_word(bytes, 4U);
	if (action < KL_SYSTEM_POWER_POWEROFF || action > KL_SYSTEM_POWER_SUSPEND) {
		system_result(object, KL_SYSTEM_POWER_EVENT_RESULT, number, KL_SYSTEM_RESULT_INVALID);
		return 0;
	}

	/*
	 * A sleep where sessiond answers it (zedBSD) goes through the
	 * compositor's sleep, which locks the session first (ws052-p012,
	 * section 1.3 of plan/ws052/phase007/phase.md); the result says it was
	 * taken, not that the machine slept.
	 */
	answers = kwl_sleep_answers(object->client->server);
	if (action == KL_SYSTEM_POWER_SUSPEND && answers) {
		error = kwl_sleep_request(object->client->server, KWL_SLEEP_VIA_APP);
		printf("KWL SYSTEM power client=%llu action=%u error=%d\n", (unsigned long long)object->client->number, action, error);
		system_result(object, KL_SYSTEM_POWER_EVENT_RESULT, number, system_result_of(error));
		return 0;
	}

	/*
	 * Asked of the session manager on this thread: the backend's record of
	 * the action asked is the event loop's (a zedBSD session offers none:
	 * unsupported at once; logind answers its one call).
	 */
	error = kl_backend_power_action(object->client->server->backend, action);
	printf("KWL SYSTEM power client=%llu action=%u error=%d\n", (unsigned long long)object->client->number, action, error);

	/* A Power Off or Restart sent is kept in mind, for the words of its failure (handoff.c). */
	if (error == 0 && action != KL_SYSTEM_POWER_SUSPEND)
		object->client->server->power_restart = (action == KL_SYSTEM_POWER_REBOOT);
	system_result(object, KL_SYSTEM_POWER_EVENT_RESULT, number, system_result_of(error));

	/* Succeeded: the request is answered. */
	return 0;
}

/* Carries out a request of a devices object: an eject, or a mount (since version 5), sent to volumed. */
static int
system_devices_request(
	struct kwl_object *object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	struct system_devices_wait *wait;
	uint32_t request;
	uint32_t number;
	char *id;
	size_t end;
	int mount;
	int error;

	/* The object goes. */
	if (opcode == KL_SYSTEM_DEVICES_DESTROY) {
		if (size != 0U)
			return EPROTO;
		kwl_object_destroy(object);
		return 0;
	}

	/* An eject, or a mount from an object made at version 5: its number and the device. */
	mount = 0;
	if (opcode == KL_SYSTEM_DEVICES_MOUNT && object->version >= KL_SYSTEM_DEVICES_SINCE_MOUNT)
		mount = 1;
	if ((opcode != KL_SYSTEM_DEVICES_EJECT && !mount) || size < 4U)
		return EPROTO;
	number = system_word(bytes, 0U);
	error = system_read_string(bytes, size, 4U, &id, &end);
	if (error != 0)
		return EPROTO;
	if (end != size) {
		free(id);
		return EPROTO;
	}

	/* Too many waiting: busy. */
	if (system_state.devices_count >= SYSTEM_DEVICES_WAITING) {
		free(id);
		system_result(object, KL_SYSTEM_DEVICES_EVENT_RESULT, number, KL_SYSTEM_RESULT_BUSY);
		return 0;
	}

	/* Sent to volumed; the answer comes later, or the failure to send now. */
	request = 0U;
	error = kwl_media_ask(mount, id, &request);
	printf("KWL SYSTEM devices client=%llu mount=%d id=%s error=%d\n", (unsigned long long)object->client->number, mount, id, error);
	free(id);
	if (error != 0) {
		system_result(object, KL_SYSTEM_DEVICES_EVENT_RESULT, number, system_result_of(error));
		return 0;
	}

	/* Kept until volumed answers. */
	wait = &system_state.devices[system_state.devices_count];
	system_state.devices_count++;
	wait->request = request;
	wait->client = object->client->number;
	wait->object = object->id;
	wait->number = number;

	/* Succeeded: the request is under way. */
	return 0;
}

/*
 * Carries out a request of an account object (ws160-p002): a password
 * change, or an administrator's change of the accounts (since version 8,
 * ws089-p026), is given to the file I/O thread, or is answered busy,
 * invalid or failed at once.  The passwords and the operation are wiped from the
 * request and the copies.
 */
static int
system_account_request(
	struct kwl_object *object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	struct system_account_job *job;
	uint32_t number;
	char *current;
	char *fresh;
	size_t current_length;
	size_t fresh_length;
	const char *kind;
	size_t limit;
	size_t next;
	size_t end;
	int error;

	/* The object goes. */
	if (opcode == KL_SYSTEM_ACCOUNT_DESTROY) {
		if (size != 0U)
			return EPROTO;
		kwl_object_destroy(object);
		return 0;
	}

	/* A key's own operation, or its options, since version 25 (ws199-p001). */
	if (opcode >= KL_SYSTEM_ACCOUNT_KEY_INFO && opcode <= KL_SYSTEM_ACCOUNT_SET_KEY_OPTIONS) {
		if (object->version < KL_SYSTEM_SINCE_KEY_OPS)
			return EPROTO;
		error = system_account_key_op(object, opcode, bytes, size);
		return error;
	}

	/* A security key's addition or removal since version 14 (ws172-p003). */
	if (opcode == KL_SYSTEM_ACCOUNT_ADD_KEY || opcode == KL_SYSTEM_ACCOUNT_REMOVE_KEY) {
		if (object->version < KL_SYSTEM_SINCE_KEYS)
			return EPROTO;
		error = system_account_key(object, opcode, bytes, size);
		return error;
	}

	/* The sign-in methods' change since version 26 (WS200). */
	if (opcode == KL_SYSTEM_ACCOUNT_SET_METHODS) {
		if (object->version < KL_SYSTEM_SINCE_METHODS)
			return EPROTO;
		error = system_account_methods(object, bytes, size);
		return error;
	}

	/* The change of the PIN through the compositor's dialog since version 42. */
	if (opcode == KL_SYSTEM_ACCOUNT_CHANGE) {
		if (object->version < KL_SYSTEM_SINCE_SIGN_IN)
			return EPROTO;
		error = system_account_change(object, bytes, size);
		return error;
	}

	/* The PIN's change since version 10 (ws163-p003). */
	if (opcode == KL_SYSTEM_ACCOUNT_SET_PIN) {
		if (object->version < KL_SYSTEM_SINCE_PIN)
			return EPROTO;
		error = system_account_pin(object, bytes, size);
		return error;
	}

	/* A password change (its two passwords), or an administration since version 8 (the password and the operation). */
	if (opcode == KL_SYSTEM_ACCOUNT_ADMINISTER && object->version < KL_SYSTEM_SINCE_ADMINISTER)
		return EPROTO;
	if ((opcode != KL_SYSTEM_ACCOUNT_SET_PASSWORD && opcode != KL_SYSTEM_ACCOUNT_ADMINISTER) || size < 4U)
		return EPROTO;
	number = system_word(bytes, 0U);
	current = NULL;
	fresh = NULL;
	error = system_read_string(bytes, size, 4U, &current, &next);
	if (error == 0)
		error = system_read_string(bytes, size, next, &fresh, &end);
	if (error == 0 && end != size)
		error = EPROTO;

	/* The request's own bytes held the passwords: wiped now that they are copied (the message is taken). */
	system_wipe((char *)(uintptr_t)bytes, size);
	if (error != 0) {
		/* A malformed request: what was copied goes. */
		if (current != NULL) {
			system_wipe(current, strlen(current));
			free(current);
		}

		/* Both of them. */
		if (fresh != NULL) {
			system_wipe(fresh, strlen(fresh));
			free(fresh);
		}

		/* The client is ended. */
		return EPROTO;
	}

	/* One change at a time; passwords that fit, or the password and an operation that fit. */
	current_length = strlen(current);
	fresh_length = strlen(fresh);
	limit = KL_SYSTEM_PASSWORD_MAX;
	if (opcode == KL_SYSTEM_ACCOUNT_ADMINISTER)
		limit = KL_SYSTEM_OPERATION_MAX;
	error = 0;
	if (system_account_busy)
		error = EBUSY;
	if (error == 0 && (current_length > KL_SYSTEM_PASSWORD_MAX || fresh_length > limit))
		error = EINVAL;

	/* The job's record. */
	job = NULL;
	if (error == 0) {
		job = calloc(1U, sizeof(*job));
		if (job == NULL)
			error = ENOMEM;
	}

	/* The job's inputs: the second string is the new password, or the operation. */
	if (error == 0) {
		memcpy(job->current, current, current_length + 1U);
		if (opcode == KL_SYSTEM_ACCOUNT_ADMINISTER) {
			memcpy(job->operation, fresh, fresh_length + 1U);
			job->administer = 1U;
		} else {
			memcpy(job->fresh, fresh, fresh_length + 1U);
		}

		/* Records who asked, so that the answer finds the object. */
		job->client = object->client->number;
		job->object = object->id;
		job->number = number;
	}

	/* The copies go. */
	system_wipe(current, current_length);
	system_wipe(fresh, fresh_length);
	free(current);
	free(fresh);

	/* Refused: the answer is now. */
	if (error != 0) {
		system_result(object, KL_SYSTEM_ACCOUNT_EVENT_RESULT, number, system_result_of(error));
		return 0;
	}

	/* Given: the answer comes when the change is made. */
	system_account_busy = 1U;
	kind = "set-password";
	if (job->administer)
		kind = "administer";
	printf("KWL SYSTEM account %s client=%llu number=%u\n", kind, (unsigned long long)job->client, number);

	/* The file I/O thread makes the change; without it, the change is made here. */
	error = kwl_io_file_submit(object->client->server, &job->lane, &system_account_ops, 0U);
	if (error != 0) {
		system_account_run(&job->lane);
		system_account_done(object->client->server, &job->lane);
	}

	/* Succeeded: the request is answered, now or when the change is made. */
	return 0;
}

/*
 * Takes change(number, surface, what) of an account object: a change of the
 * PIN the person works on in surface, which the session manager makes after
 * asking in the compositor's dialog.  A refusal is answered at once; a change
 * passed on is answered by kwl_backend_session_change.
 */
static int
system_account_change(
	struct kwl_object *object,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_server *server;
	struct kwl_object *surface;
	enum kwl_confirm_change confirm;
	enum kwl_confirm_have have;
	uint32_t number;
	uint32_t surface_id;
	uint32_t what;
	unsigned backend_what;
	unsigned origin;
	int available;
	int busy;
	int error;

	/* The number, the surface and what is changed. */
	if (size != 12U)
		return EPROTO;
	number = system_word(bytes, 0U);
	surface_id = system_word(bytes, 4U);
	what = system_word(bytes, 8U);
	server = object->client->server;

	/* Without the dialog there is no change. */
	available = kwl_confirm_ask_available(server);
	if (!available) {
		system_result(object, KL_SYSTEM_ACCOUNT_EVENT_RESULT, number, KL_SYSTEM_RESULT_UNSUPPORTED);
		return 0;
	}

	/* A change the protocol names, as the dialog and the backend know it. */
	switch (what) {
	case KL_SYSTEM_CHANGE_SET_PIN:
		confirm = KWL_CONFIRM_CHANGE_PIN;
		backend_what = KL_BACKEND_CHANGE_PIN;
		break;
	case KL_SYSTEM_CHANGE_SET_SECURE_PIN:
		confirm = KWL_CONFIRM_CHANGE_SECURE_PIN;
		backend_what = KL_BACKEND_CHANGE_SECURE_PIN;
		break;
	case KL_SYSTEM_CHANGE_RENEW_SECURE_PIN:
		confirm = KWL_CONFIRM_CHANGE_SECURE_PIN;
		backend_what = KL_BACKEND_CHANGE_SECURE_PIN_CHANGED;
		break;
	default:
		system_result(object, KL_SYSTEM_ACCOUNT_EVENT_RESULT, number, KL_SYSTEM_RESULT_INVALID);
		return 0;
	}

	/* One change or dialog at a time, and none on the locked screen. */
	busy = system_change_busy(server);
	if (busy) {
		system_result(object, KL_SYSTEM_ACCOUNT_EVENT_RESULT, number, KL_SYSTEM_RESULT_BUSY);
		return 0;
	}

	/* The window the person works in: the client's surface, with the keyboard on one of the client's. */
	surface = NULL;
	if (surface_id != 0U)
		surface = kwl_find(object->client, surface_id);
	if (surface == NULL || surface->kind != KWL_SURFACE || server->focus == NULL || server->focus->client != object->client) {
		system_result(object, KL_SYSTEM_ACCOUNT_EVENT_RESULT, number, KL_SYSTEM_RESULT_INVALID);
		return 0;
	}

	/* The PIN there now, for the dialog's words. */
	have = KWL_CONFIRM_HAVE_NONE;
	if (system_state.enrolled_pin == KL_BACKEND_PIN_SET)
		have = KWL_CONFIRM_HAVE_PIN;
	else if (system_state.enrolled_pin == KL_BACKEND_PIN_SECURE)
		have = KWL_CONFIRM_HAVE_SECURE_PIN;

	/* The dialog is readied; it opens with the manager's first question. */
	origin = system_change_origin(object->client, surface);
	error = kwl_confirm_ask_begin(server, surface, confirm, have);
	if (error != 0) {
		system_result(object, KL_SYSTEM_ACCOUNT_EVENT_RESULT, number, system_result_of(error));
		return 0;
	}

	/* The session manager is asked; a dialog readied for a change that cannot be asked goes. */
	error = kl_backend_session_change(server->backend, origin, backend_what);
	if (error != 0) {
		kwl_confirm_ask_close(server, "start");
		system_result(object, KL_SYSTEM_ACCOUNT_EVENT_RESULT, number, system_result_of(error));
		return 0;
	}

	/* Records who asked, so that the end finds the object. */
	system_state.change.client = object->client->number;
	system_state.change.object = object->id;
	system_state.change.number = number;
	system_state.change_waiting = 1U;
	system_state.change_what = what;
	printf("KWL SYSTEM account change client=%llu number=%u what=%u origin=%u\n", (unsigned long long)object->client->number, number, what, origin);

	/* Succeeded: the answer comes with the manager's end. */
	return 0;
}

/* Tells whether a change of the PIN cannot begin now: the screen is locked, one is under way, or another dialog shows. */
static int
system_change_busy(
	struct kwl_server *server)
{
	int showing;

	/* The lock screen, or a change not over yet. */
	if (server->locked || system_state.change_waiting)
		return 1;

	/* The dialogs that have the input. */
	showing = kwl_system_dialog_showing();
	if (showing)
		return 1;
	showing = kwl_bluetooth_ask_showing();
	if (showing)
		return 1;
	showing = kwl_power_dialog_showing(server);
	if (showing)
		return 1;

	/* Free. */
	return 0;
}

/*
 * Says who a change comes from: the desktop's Settings just used by the
 * person, Settings with no press for a while, or another program.
 */
static unsigned
system_change_origin(
	const struct kwl_client *client,
	struct kwl_object *surface)
{
	struct kwl_object *root;
	uint64_t now;
	int same;

	/* Only the desktop's Settings speaks for the person; a program not known is another. */
	same = -1;
	if (client->program != NULL)
		same = strcmp(client->program, KWL_CONFIRM_ASK_SETTINGS);
	if (same != 0)
		return KL_BACKEND_ORIGIN_OTHER_PROGRAM;

	/* The window's last press: none, or an old one, is nobody's. */
	root = kwl_key_ask_root(surface);
	if (root == NULL || root->key_pressed_ms == 0U)
		return KL_BACKEND_ORIGIN_STALE;
	now = kwl_milliseconds();
	if (now - root->key_pressed_ms > KWL_CONFIRM_ASK_FRESH_MS)
		return KL_BACKEND_ORIGIN_STALE;

	/* The person just used it. */
	return KL_BACKEND_ORIGIN_PERSON;
}

/*
 * Changes the password or the accounts through libkeiland-backend, on the
 * file I/O thread; the passwords and the operation are wiped once used.
 */
static void
system_account_run(
	struct kwl_lane_job *lane_job)
{
	struct system_account_job *job;
	int error;

	/* The change: an administration (with a refusal's word), or the user's password. */
	job = (struct system_account_job *)lane_job;
	job->reason[0] = '\0';
	if (job->administer)
		error = kl_backend_account_administer(job->current, job->operation, job->reason, sizeof(job->reason));
	else
		error = kl_backend_account_set_password(job->current, job->fresh);
	job->error = error;

	/* No password or operation stays. */
	system_wipe(job->current, sizeof(job->current));
	system_wipe(job->fresh, sizeof(job->fresh));
	system_wipe(job->operation, sizeof(job->operation));
}

/* Answers an account's change that was made: the asking object, if it is still there. */
static void
system_account_done(
	void *context,
	struct kwl_lane_job *lane_job)
{
	unsigned char payload[SYSTEM_EVENT_MAX];
	struct system_account_job *job;
	struct kwl_server *server;
	struct kwl_client *client;
	struct kwl_object *object;
	size_t offset;

	/* The next change may come. */
	server = context;
	job = (struct system_account_job *)lane_job;
	system_account_busy = 0U;

	/* The children that ended meanwhile are collected by the next pass. */
	kwl_thread_wake(server->wake[1]);
	printf("KWL SYSTEM account result client=%llu number=%u error=%d reason=%s\n", (unsigned long long)job->client, job->number, job->error, job->reason);

	/* The asking object, when its client and it are still there. */
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->number != job->client || client->fatal)
			continue;
		object = kwl_find(client, job->object);
		if (object == NULL || object->dead || object->kind != KWL_SYSTEM_ACCOUNT)
			break;

		/* A refusal's word first (an administration's), then the result. */
		if (job->administer && job->reason[0] != '\0') {
			offset = system_put_word(payload, 0U, job->number);
			offset = system_put_string(payload, offset, job->reason);
			(void)kwl_emit(object->client, object->id, KL_SYSTEM_ACCOUNT_EVENT_REFUSED, payload, offset);
		}

		/* The result. */
		system_result(object, KL_SYSTEM_ACCOUNT_EVENT_RESULT, job->number, system_result_of(job->error));
		break;
	}

	/* The record. */
	free(job);
}

/* Frees an account's change that was not made (the thread stopped before it); no password stays. */
static void
system_account_drop(
	struct kwl_lane_job *lane_job)
{
	struct system_account_job *job;

	/* The passwords and the operation, then the record. */
	job = (struct system_account_job *)lane_job;
	system_account_busy = 0U;
	system_wipe(job->current, sizeof(job->current));
	system_wipe(job->fresh, sizeof(job->fresh));
	system_wipe(job->operation, sizeof(job->operation));
	free(job);
}

/*
 * Carries out an account's set_pin (ws163-p003): the password and the PIN
 * are copied out of the request and wiped from it, and the change starts
 * (its result comes with sessiond's check) or is answered at once.
 */
static int
system_account_pin(
	struct kwl_object *object,
	const unsigned char *bytes,
	size_t size)
{
	uint32_t number;
	char *current;
	char *pin;
	size_t next;
	size_t end;
	int error;

	/* The request's number, the password and the PIN. */
	if (size < 4U)
		return EPROTO;
	number = system_word(bytes, 0U);
	current = NULL;
	pin = NULL;
	error = system_read_string(bytes, size, 4U, &current, &next);
	if (error == 0)
		error = system_read_string(bytes, size, next, &pin, &end);
	if (error == 0 && end != size)
		error = EPROTO;

	/* The request's own bytes held them: wiped now that they are copied. */
	system_wipe((char *)(uintptr_t)bytes, size);

	/* The change starts, unless the request was malformed. */
	if (error == 0)
		error = system_pin_begin(object, number, current, pin);

	/* The copies go. */
	if (current != NULL) {
		system_wipe(current, strlen(current));
		free(current);
	}

	/* Both of them. */
	if (pin != NULL) {
		system_wipe(pin, strlen(pin));
		free(pin);
	}

	/* A malformed request ends the client. */
	if (error == EPROTO)
		return EPROTO;

	/* A change that could not start is answered now. */
	if (error != 0)
		system_result(object, KL_SYSTEM_ACCOUNT_EVENT_RESULT, number, system_result_of(error));

	/* Succeeded: the request is answered, or its answer comes with the check. */
	return 0;
}

/*
 * Starts a PIN's change: checks what it can here and asks the session
 * manager to set or remove the PIN (zedBSD: sessiond's ENROLL pin or
 * REMOVE pin, ws172-p002).  Returns 0 when asked, or the errno value to
 * answer with.
 */
static int
system_pin_begin(
	struct kwl_object *object,
	uint32_t number,
	const char *current,
	const char *pin)
{
	struct kl_backend *backend;
	size_t current_length;
	int valid;
	int managed;
	int error;

	/* One change at a time. */
	if (system_state.pin_waiting)
		return EBUSY;

	/* A password that fits. */
	current_length = strlen(current);
	if (current_length == 0U || current_length > KL_SYSTEM_PASSWORD_MAX)
		return EINVAL;

	/* Four to six digits, or nothing for a removal. */
	valid = system_pin_valid(pin);
	if (pin[0] != '\0' && !valid)
		return EINVAL;

	/* Only a session manager keeps the PIN. */
	backend = object->client->server->backend;
	managed = kl_backend_session_managed(backend);
	if (!managed)
		return ENOTSUP;

	/* The change; the answer comes through kwl_system_pin_answer. */
	error = kl_backend_session_set_pin(backend, current, pin);
	printf("KWL SYSTEM account pin client=%llu number=%u remove=%d error=%d\n", (unsigned long long)object->client->number, number, pin[0] == '\0', error);
	if (error != 0)
		return error;

	/* The change waits for the answer. */
	system_state.pin.client = object->client->number;
	system_state.pin.object = object->id;
	system_state.pin.number = number;
	system_state.pin_waiting = 1U;

	/* Succeeded: the change is asked. */
	return 0;
}

/*
 * Carries out an account's add_key (the password, the label, the key's
 * PIN) or remove_key (the password, the reference), version 14: the
 * strings are copied out of the request and wiped from it, and the change
 * starts or is answered at once.
 */
static int
system_account_key(
	struct kwl_object *object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	uint32_t number;
	char *password;
	char *argument;
	char *pin;
	size_t next;
	size_t end;
	int error;

	/* The request's number and its strings: two for a removal, three for an addition. */
	if (size < 4U)
		return EPROTO;
	number = system_word(bytes, 0U);
	password = NULL;
	argument = NULL;
	pin = NULL;
	error = system_read_string(bytes, size, 4U, &password, &next);
	if (error == 0)
		error = system_read_string(bytes, size, next, &argument, &end);
	if (error == 0 && opcode == KL_SYSTEM_ACCOUNT_ADD_KEY)
		error = system_read_string(bytes, size, end, &pin, &end);
	if (error == 0 && end != size)
		error = EPROTO;

	/* The request's own bytes held them: wiped now that they are copied. */
	system_wipe((char *)(uintptr_t)bytes, size);

	/* The change starts, unless the request was malformed. */
	if (error == 0)
		error = system_key_begin(object, number, opcode, password, argument, pin);

	/* The copies go, the secrets wiped. */
	if (password != NULL) {
		system_wipe(password, strlen(password));
		free(password);
	}

	/* The label or the reference, then the key's PIN. */
	free(argument);
	if (pin != NULL) {
		system_wipe(pin, strlen(pin));
		free(pin);
	}

	/* A malformed request ends the client. */
	if (error == EPROTO)
		return EPROTO;

	/* A change that could not start is answered now. */
	if (error != 0)
		system_result(object, KL_SYSTEM_ACCOUNT_EVENT_RESULT, number, system_result_of(error));

	/* Succeeded: the request is answered, or its answer comes with the check. */
	return 0;
}

/*
 * Starts a key's addition or removal through the session manager
 * (zedBSD: sessiond's ENROLL fido2 or REMOVE fido2).  Returns 0 when
 * asked, or the errno value to answer with.
 */
static int
system_key_begin(
	struct kwl_object *object,
	uint32_t number,
	uint32_t opcode,
	const char *password,
	const char *argument,
	const char *pin)
{
	struct kl_backend *backend;
	size_t length;
	int managed;
	int error;

	/* One change at a time, a password that fits. */
	if (system_state.pin_waiting)
		return EBUSY;
	length = strlen(password);
	if (length == 0U || length > KL_SYSTEM_PASSWORD_MAX)
		return EINVAL;

	/* Only a session manager keeps the keys. */
	backend = object->client->server->backend;
	managed = kl_backend_session_managed(backend);
	if (!managed)
		return ENOTSUP;

	/* The addition (the backend checks the label and the PIN) or the removal; the answer comes through kwl_system_pin_answer. */
	if (opcode == KL_SYSTEM_ACCOUNT_ADD_KEY)
		error = kl_backend_session_add_key(backend, password, argument, pin);
	else
		error = kl_backend_session_remove_key(backend, password, argument);
	printf("KWL SYSTEM account key client=%llu number=%u add=%d error=%d\n", (unsigned long long)object->client->number, number,
	    opcode == KL_SYSTEM_ACCOUNT_ADD_KEY, error);
	if (error != 0)
		return error;

	/* The change waits for the answer; its touch is told. */
	system_state.pin.client = object->client->number;
	system_state.pin.object = object->id;
	system_state.pin.number = number;
	system_state.pin_waiting = 1U;
	system_state.pin_key = 1U;
	if (opcode == KL_SYSTEM_ACCOUNT_ADD_KEY)
		system_state.pin_kind = SYSTEM_PIN_ADD_KEY;
	else
		system_state.pin_kind = SYSTEM_PIN_CHANGE;

	/* Succeeded: the change is asked. */
	return 0;
}

/*
 * Carries out a key's own operation (ws199-p001): key_info (the request's
 * number), key_pin (the current PIN, empty for a first one, and the new
 * one), key_reset (the password), key_cancel.  The strings are copied out
 * of the request and wiped from it.  While the screen is locked they are
 * answered busy (review-2 N5).
 */
static int
system_account_key_op(
	struct kwl_object *object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_server *server;
	uint32_t values[2];
	uint32_t number;
	char *first;
	char *second;
	size_t next;
	size_t end;
	int error;

	/* key_cancel: the operation this client asked, stopped. */
	server = object->client->server;
	if (opcode == KL_SYSTEM_ACCOUNT_KEY_CANCEL) {
		if (size != 0U)
			return EPROTO;
		if (system_state.pin_waiting && system_state.pin.client == object->client->number)
			kwl_system_keys_cancel(server, "asked");
		return 0;
	}

	/* The request's number and its strings: none, one (the password) or two (the PINs). */
	if (size < 4U)
		return EPROTO;
	number = system_word(bytes, 0U);
	first = NULL;
	second = NULL;
	error = 0;
	end = 4U;
	if (opcode != KL_SYSTEM_ACCOUNT_KEY_INFO)
		error = system_read_string(bytes, size, 4U, &first, &end);
	if (error == 0 && opcode == KL_SYSTEM_ACCOUNT_KEY_PIN) {
		next = end;
		error = system_read_string(bytes, size, next, &second, &end);
	}

	/* The options' two words after the password. */
	values[0] = 0U;
	values[1] = 0U;
	if (error == 0 && opcode == KL_SYSTEM_ACCOUNT_SET_KEY_OPTIONS) {
		if (size - end != 8U) {
			error = EPROTO;
		} else {
			values[0] = system_word(bytes, end);
			values[1] = system_word(bytes, end + 4U);
			end += 8U;
		}
	}

	/* Nothing after them. */
	if (error == 0 && end != size)
		error = EPROTO;

	/* The request's own bytes held them: wiped now that they are copied. */
	system_wipe((char *)(uintptr_t)bytes, size);

	/* The operation starts, unless the request was malformed or the screen is locked. */
	if (error == 0 && server->locked)
		error = EBUSY;
	if (error == 0 && opcode == KL_SYSTEM_ACCOUNT_SET_KEY_OPTIONS) {
		error = system_key_options_begin(object, number, first, values[0], values[1]);
	} else if (error == 0) {
		error = system_key_op_begin(object, number, opcode, first, second);
	}

	/* The copies go, the secrets wiped. */
	if (first != NULL) {
		system_wipe(first, strlen(first));
		free(first);
	}

	/* The second string. */
	if (second != NULL) {
		system_wipe(second, strlen(second));
		free(second);
	}

	/* A malformed request ends the client. */
	if (error == EPROTO)
		return EPROTO;

	/* An operation that could not start is answered now. */
	if (error != 0)
		system_result(object, KL_SYSTEM_ACCOUNT_EVENT_RESULT, number, system_result_of(error));
	return 0;
}

/* Starts a key's own operation through the session manager.  Returns 0 when asked, or the errno value to answer with. */
static int
system_key_op_begin(
	struct kwl_object *object,
	uint32_t number,
	uint32_t opcode,
	const char *first,
	const char *second)
{
	struct kl_backend *backend;
	const char *current;
	int managed;
	int error;

	/* One change at a time, through a session manager. */
	if (system_state.pin_waiting)
		return EBUSY;
	backend = object->client->server->backend;
	managed = kl_backend_session_managed(backend);
	if (!managed)
		return ENOTSUP;

	/* What the keys are, a PIN (an empty current: the first PIN), or a reset. */
	if (opcode == KL_SYSTEM_ACCOUNT_KEY_INFO) {
		error = kl_backend_session_key_info(backend);
	} else if (opcode == KL_SYSTEM_ACCOUNT_KEY_PIN) {
		current = first;
		if (current[0] == '\0')
			current = NULL;
		error = kl_backend_session_key_pin(backend, current, second);
	} else {
		error = kl_backend_session_key_reset(backend, first);
	}

	/* Logged (without a secret). */
	printf("KWL SYSTEM account key op client=%llu number=%u opcode=%u error=%d\n", (unsigned long long)object->client->number, number, opcode,
	    error);
	if (error != 0)
		return error;

	/* The operation waits for its answer; a PIN's or a reset's touch and replug are told. */
	system_state.pin.client = object->client->number;
	system_state.pin.object = object->id;
	system_state.pin.number = number;
	system_state.pin_waiting = 1U;
	system_state.pin_kind = SYSTEM_PIN_KEYOP;
	system_state.pin_key = 1U;
	if (opcode == KL_SYSTEM_ACCOUNT_KEY_INFO) {
		system_state.pin_kind = SYSTEM_PIN_KEYINFO;
		system_state.pin_key = 0U;
	}

	/* Succeeded: the operation is asked. */
	return 0;
}

/* Starts a change of the key's options through the session manager (SETOPTIONS).  Returns 0 when asked, or the errno value to answer with. */
static int
system_key_options_begin(
	struct kwl_object *object,
	uint32_t number,
	const char *password,
	uint32_t key_pin,
	uint32_t key_touch)
{
	struct kl_backend *backend;
	size_t length;
	int managed;
	int error;

	/* One change at a time, a password that fits, values of 0 or 1. */
	if (system_state.pin_waiting)
		return EBUSY;
	length = strlen(password);
	if (length == 0U || length > KL_SYSTEM_PASSWORD_MAX || key_pin > 1U || key_touch > 1U)
		return EINVAL;
	backend = object->client->server->backend;
	managed = kl_backend_session_managed(backend);
	if (!managed)
		return ENOTSUP;

	/* The change; the answer comes through kwl_system_pin_answer. */
	error = kl_backend_session_set_options(backend, password, key_pin, key_touch);
	printf("KWL SYSTEM account key options client=%llu number=%u pin=%u touch=%u error=%d\n", (unsigned long long)object->client->number, number, key_pin,
	    key_touch, error);
	if (error != 0)
		return error;

	/* The change waits for its answer. */
	system_state.pin.client = object->client->number;
	system_state.pin.object = object->id;
	system_state.pin.number = number;
	system_state.pin_waiting = 1U;
	system_state.pin_kind = SYSTEM_PIN_CHANGE;
	system_state.pin_key = 0U;
	return 0;
}

/*
 * Carries out set_methods (WS200): the request's number, the password and
 * the methods' bits.  The password is copied out of the request and wiped
 * from it.  While the screen is locked it is answered busy.
 */
static int
system_account_methods(
	struct kwl_object *object,
	const unsigned char *bytes,
	size_t size)
{
	struct kwl_server *server;
	uint32_t number;
	uint32_t methods;
	char *password;
	size_t end;
	int error;

	/* The request's number, the password, and the methods' word after it, nothing more. */
	if (size < 4U)
		return EPROTO;
	server = object->client->server;
	number = system_word(bytes, 0U);
	password = NULL;
	methods = 0U;
	error = system_read_string(bytes, size, 4U, &password, &end);
	if (error == 0 && size - end != 4U)
		error = EPROTO;
	if (error == 0)
		methods = system_word(bytes, end);

	/* The request's own bytes held the password: wiped now that it is copied. */
	system_wipe((char *)(uintptr_t)bytes, size);

	/* The change starts, unless the request was malformed or the screen is locked. */
	if (error == 0 && server->locked)
		error = EBUSY;
	if (error == 0)
		error = system_methods_begin(object, number, password, methods);

	/* The copy goes, wiped. */
	if (password != NULL) {
		system_wipe(password, strlen(password));
		free(password);
	}

	/* A malformed request ends the client. */
	if (error == EPROTO)
		return EPROTO;

	/* A change that could not start is answered now. */
	if (error != 0)
		system_result(object, KL_SYSTEM_ACCOUNT_EVENT_RESULT, number, system_result_of(error));
	return 0;
}

/* Starts a change of the sign-in methods through the session manager (SETMETHODS).  Returns 0 when asked, or the errno value to answer with. */
static int
system_methods_begin(
	struct kwl_object *object,
	uint32_t number,
	const char *password,
	uint32_t methods)
{
	struct kl_backend *backend;
	size_t length;
	int managed;
	int error;

	/* One change at a time, a password that fits, known methods with the password or a key. */
	if (system_state.pin_waiting)
		return EBUSY;
	length = strlen(password);
	if (length == 0U || length > KL_SYSTEM_PASSWORD_MAX)
		return EINVAL;
	if ((methods & ~KL_BACKEND_METHODS_ALL) != 0U)
		return EINVAL;
	if ((methods & (KL_BACKEND_METHOD_PASSWORD | KL_BACKEND_METHOD_KEY)) == 0U)
		return EINVAL;
	backend = object->client->server->backend;
	managed = kl_backend_session_managed(backend);
	if (!managed)
		return ENOTSUP;

	/* The change; the answer comes through kwl_system_pin_answer. */
	error = kl_backend_session_set_methods(backend, password, methods);
	printf("KWL SYSTEM account methods client=%llu number=%u methods=%u error=%d\n", (unsigned long long)object->client->number, number, methods,
	    error);
	if (error != 0)
		return error;

	/* The change waits for its answer. */
	system_state.pin.client = object->client->number;
	system_state.pin.object = object->id;
	system_state.pin.number = number;
	system_state.pin_waiting = 1U;
	system_state.pin_kind = SYSTEM_PIN_CHANGE;
	system_state.pin_key = 0U;
	return 0;
}

/* Tells whether a PIN is four to six decimal digits. */
static int
system_pin_valid(
	const char *pin)
{
	size_t index;

	/* Digits up to the end, six at most. */
	for (index = 0U; pin[index] != '\0'; index++) {
		if (index >= SYSTEM_PIN_MAX)
			return 0;
		if (pin[index] < '0' || pin[index] > '9')
			return 0;
	}

	/* Succeeded when there are four at least. */
	return index >= SYSTEM_PIN_MIN;
}

/* Tells an account object what the user has enrolled, when it is known and the object is new enough to hear it. */
static void
system_account_enrolled(
	struct kwl_object *object)
{
	unsigned char payload[128];
	uint32_t words[2];
	uint32_t sign_in[3];
	size_t offset;
	size_t index;
	int confirms;
	int chip;

	/* Only known state, to an object of version 11 or later. */
	if (!system_state.enrolled_known)
		return;
	if (object->version < KL_SYSTEM_SINCE_ENROLLED)
		return;

	/* Each key, to an object of version 14 or later (ws172-p003). */
	if (object->version >= KL_SYSTEM_SINCE_KEYS) {
		for (index = 0U; index < system_state.enrolled_list_count; index++) {
			offset = system_put_string(payload, 0U, system_state.enrolled_list[index].ref);
			offset = system_put_string(payload, offset, system_state.enrolled_list[index].label);
			(void)kwl_emit(object->client, object->id, KL_SYSTEM_ACCOUNT_EVENT_KEY, payload, offset);
		}
	}

	/* The sign-in methods, to an object of version 26 or later (WS200). */
	if (object->version >= KL_SYSTEM_SINCE_METHODS) {
		words[0] = system_state.enrolled_methods;
		(void)kwl_emit(object->client, object->id, KL_SYSTEM_ACCOUNT_EVENT_METHODS, words, sizeof(words[0]));
	}

	/* The key's options, to an object of version 25 or later (ws199-p001). */
	if (object->version >= KL_SYSTEM_SINCE_KEY_OPS) {
		words[0] = system_state.enrolled_key_pin;
		words[1] = system_state.enrolled_key_touch;
		(void)kwl_emit(object->client, object->id, KL_SYSTEM_ACCOUNT_EVENT_OPTIONS, words, sizeof(words));
	}

	/* What the user signs in with, where the compositor's dialog changes it: told before enrolled. */
	confirms = kwl_confirm_ask_available(object->client->server);
	if (object->version >= KL_SYSTEM_SINCE_SIGN_IN && confirms) {
		sign_in[0] = KL_SYSTEM_PIN_NONE;
		if (system_state.enrolled_pin == KL_BACKEND_PIN_SET)
			sign_in[0] = KL_SYSTEM_PIN_SET;
		else if (system_state.enrolled_pin == KL_BACKEND_PIN_SECURE)
			sign_in[0] = KL_SYSTEM_PIN_SECURE;
		chip = kl_backend_session_chip(object->client->server->backend);
		sign_in[1] = 0U;
		if (chip != 0)
			sign_in[1] = 1U;
		sign_in[2] = 1U;
		(void)kwl_emit(object->client, object->id, KL_SYSTEM_ACCOUNT_EVENT_SIGN_IN, sign_in, sizeof(sign_in));
	}

	/* Whether a PIN is set, and the security keys. */
	words[0] = 0U;
	if (system_state.enrolled_pin != KL_BACKEND_PIN_NONE)
		words[0] = 1U;
	words[1] = system_state.enrolled_keys;
	(void)kwl_emit(object->client, object->id, KL_SYSTEM_ACCOUNT_EVENT_ENROLLED, words, sizeof(words));
}

/*
 * Asks sessiond what the user has enrolled when that is wanted (an account
 * object was made, or a PIN changed) and no other request is under way;
 * and once, removes the WS163 mock's ~/.config/keiland/pin, which nothing
 * reads any more.
 */
static void
system_enrolled_tick(
	struct kwl_server *server)
{
	char home[SYSTEM_HOME_MAX];
	char path[SYSTEM_HOME_MAX + 32U];
	int managed;
	int error;

	/* Only a session sessiond started. */
	managed = kl_backend_session_managed(server->backend);
	if (!managed)
		return;

	/* The mock's PIN file goes once (ws172-p002: it is not carried over). */
	if (!system_state.pin_file_gone) {
		system_state.pin_file_gone = 1U;
		error = kwl_settings_home(home, sizeof(home));
		if (error == 0) {
			snprintf(path, sizeof(path), "%s/.config/keiland/pin", home);
			error = unlink(path);
			if (error == 0)
				printf("KWL SYSTEM removed the old PIN file\n");
		}
	}

	/*
	 * Asked when wanted and not asked already, once the display has been
	 * handed over (sessiond reads nothing of a session's before its READY);
	 * while another request waits for sessiond's answer, it is asked when
	 * that answer comes (kwl_system_session_free).
	 */
	if (!system_state.enrolled_wanted || system_state.enrolled_asked || !server->handed_over)
		return;
	error = kl_backend_session_enrolled(server->backend);
	if (error == EBUSY)
		return;
	system_state.enrolled_wanted = 0U;
	if (error == 0)
		system_state.enrolled_asked = 1U;
}

/* Sends a client's request to the network daemon; the result comes with the daemon's answer. */
static uint32_t
system_network_send(
	struct kwl_object *object,
	uint32_t number,
	uint32_t what,
	const char *ssid)
{
	struct system_network_wait *wait;
	struct kl_backend_network *watch;
	const char *named;
	unsigned request;
	size_t length;
	int error;

	/* One of the requests a client may make; a join names a network that fits. */
	request = system_network_what(what);
	if (request == KL_BACKEND_NETWORK_REQUEST_NONE)
		return KL_SYSTEM_RESULT_INVALID;
	length = strlen(ssid);
	if (length >= KL_BACKEND_NETWORK_SSID_MAX)
		return KL_SYSTEM_RESULT_INVALID;
	if (request == KL_BACKEND_NETWORK_REQUEST_JOIN && length == 0U)
		return KL_SYSTEM_RESULT_INVALID;

	/* One network request at a time, and the daemon's watch. */
	wait = &system_state.wait;
	if (wait->stage != SYSTEM_NETWORK_IDLE)
		return KL_SYSTEM_RESULT_BUSY;
	watch = kwl_network_watch();
	if (watch == NULL)
		return KL_SYSTEM_RESULT_UNAVAILABLE;

	/* The request (the system bar's may be outstanding: busy). */
	named = NULL;
	if (request == KL_BACKEND_NETWORK_REQUEST_JOIN)
		named = ssid;
	error = kl_backend_network_request(watch, request, named);
	printf("KWL SYSTEM network client=%llu request=%u error=%d\n", (unsigned long long)object->client->number, request, error);
	if (error != 0)
		return system_network_result_of(error);

	/* The answer is waited for. */
	memset(wait, 0, sizeof(*wait));
	wait->stage = SYSTEM_NETWORK_REQUEST;
	wait->request = request;
	wait->client = object->client->number;
	wait->object = object->id;
	wait->number = number;
	(void)snprintf(wait->ssid, sizeof(wait->ssid), "%s", ssid);

	/* Succeeded: the result comes with the answer. */
	return KL_SYSTEM_RESULT_OK;
}

/*
 * Reads a client's configure_wired (its number, the interface, the mode,
 * the address, netmask and router, two DNS servers) and sends it, or
 * answers at once when it cannot be.  Returns 0, or EPROTO for a request
 * that is not well formed.
 */
static int
system_network_wired(
	struct kwl_object *object,
	const unsigned char *bytes,
	size_t size)
{
	struct kl_backend_wired_config config;
	char *texts[6];
	char *rooms[6];
	size_t lengths[6];
	uint32_t number;
	uint32_t applied;
	size_t offset;
	size_t index;
	size_t length;
	int error;

	/* The number, then the interface. */
	if (size < 8U)
		return EPROTO;
	memset(&config, 0, sizeof(config));
	memset(texts, 0, sizeof(texts));
	number = system_word(bytes, 0U);
	error = system_read_string(bytes, size, 4U, &texts[0], &offset);
	if (error != 0)
		return EPROTO;

	/* The mode. */
	if (offset + 4U > size) {
		free(texts[0]);
		return EPROTO;
	}

	/* Its word. */
	config.mode = system_word(bytes, offset);
	offset += 4U;

	/* The address, netmask, router and two DNS servers. */
	for (index = 1U; index < 6U && error == 0; index++)
		error = system_read_string(bytes, size, offset, &texts[index], &offset);
	if (error != 0 || offset != size) {
		for (index = 0U; index < 6U; index++)
			free(texts[index]);
		return EPROTO;
	}

	/* Each text into its room; one too long is invalid (answered, not a protocol error). */
	rooms[0] = config.interface;
	rooms[1] = config.address;
	rooms[2] = config.netmask;
	rooms[3] = config.router;
	rooms[4] = config.dns[0];
	rooms[5] = config.dns[1];
	lengths[0] = sizeof(config.interface);
	lengths[1] = sizeof(config.address);
	lengths[2] = sizeof(config.netmask);
	lengths[3] = sizeof(config.router);
	lengths[4] = sizeof(config.dns[0]);
	lengths[5] = sizeof(config.dns[1]);
	applied = KL_SYSTEM_RESULT_OK;
	for (index = 0U; index < 6U; index++) {
		length = strlen(texts[index]);
		if (length >= lengths[index])
			applied = KL_SYSTEM_RESULT_INVALID;
		else
			memcpy(rooms[index], texts[index], length + 1U);
		free(texts[index]);
	}

	/* Sent, or answered at once when it cannot be. */
	if (applied == KL_SYSTEM_RESULT_OK)
		applied = system_network_wired_send(object, number, &config);
	if (applied != KL_SYSTEM_RESULT_OK)
		system_result(object, KL_SYSTEM_NETWORK_EVENT_RESULT, number, applied);

	/* Succeeded: the request is answered now, or with the daemon's answer. */
	return 0;
}

/* Sends a client's wired configuration to the network daemon; the result comes with the daemon's answer. */
static uint32_t
system_network_wired_send(
	struct kwl_object *object,
	uint32_t number,
	const struct kl_backend_wired_config *config)
{
	struct system_network_wait *wait;
	struct kl_backend_network *watch;
	int error;

	/* A mode of the two and an interface named (the daemon checks the rest). */
	if (config->mode != KL_BACKEND_WIRED_DHCP && config->mode != KL_BACKEND_WIRED_STATIC)
		return KL_SYSTEM_RESULT_INVALID;
	if (config->interface[0] == '\0')
		return KL_SYSTEM_RESULT_INVALID;

	/* One network request at a time, and the daemon's watch. */
	wait = &system_state.wait;
	if (wait->stage != SYSTEM_NETWORK_IDLE)
		return KL_SYSTEM_RESULT_BUSY;
	watch = kwl_network_watch();
	if (watch == NULL)
		return KL_SYSTEM_RESULT_UNAVAILABLE;

	/* The request (the system bar's may be outstanding: busy). */
	error = kl_backend_network_configure_wired(watch, config);
	printf("KWL SYSTEM network client=%llu wired interface=%s mode=%u error=%d\n", (unsigned long long)object->client->number, config->interface, config->mode, error);
	if (error != 0)
		return system_result_of(error);

	/* The answer is waited for. */
	memset(wait, 0, sizeof(*wait));
	wait->stage = SYSTEM_NETWORK_REQUEST;
	wait->request = KL_BACKEND_NETWORK_REQUEST_WIRED;
	wait->client = object->client->number;
	wait->object = object->id;
	wait->number = number;

	/* Succeeded: the result comes with the answer. */
	return KL_SYSTEM_RESULT_OK;
}

/*
 * Starts saving a key, of a client's object or the system bar's (bar):
 * on the file I/O thread now, or as soon as the network's thread is done
 * with the details; the daemon is told and the network joined after it.  Returns 0, EINVAL, EBUSY while
 * other network work waits, or ENODEV without the daemon's watch.
 */
static int
system_network_save_key(
	struct kwl_server *server,
	uint64_t client,
	uint32_t object,
	uint32_t number,
	unsigned bar,
	const char *ssid,
	const char *key)
{
	struct system_network_wait *wait;
	struct kl_backend_network *watch;
	size_t ssid_length;
	size_t key_length;

	/* A network and a key within their bounds (a WPA key is 8 to 63 characters). */
	ssid_length = strlen(ssid);
	key_length = strlen(key);
	if (ssid_length == 0U || ssid_length >= KL_BACKEND_NETWORK_SSID_MAX)
		return EINVAL;
	if (key_length < KL_BACKEND_NETWORK_KEY_MIN || key_length > KL_BACKEND_NETWORK_KEY_MAX)
		return EINVAL;

	/* One network request at a time, and the daemon's watch to tell. */
	wait = &system_state.wait;
	if (wait->stage != SYSTEM_NETWORK_IDLE)
		return EBUSY;
	watch = kwl_network_watch();
	if (watch == NULL)
		return ENODEV;

	/* The key waits for the details' reading under way, if any (the network, never the key, is logged). */
	memset(wait, 0, sizeof(*wait));
	wait->stage = SYSTEM_NETWORK_QUEUED;
	wait->request = KL_BACKEND_NETWORK_REQUEST_NONE;
	wait->op = SYSTEM_KEY_STAGE;
	wait->bar = bar;
	wait->client = client;
	wait->object = object;
	wait->number = number;
	(void)snprintf(wait->ssid, sizeof(wait->ssid), "%s", ssid);
	(void)snprintf(wait->key, sizeof(wait->key), "%s", key);
	printf("KWL SYSTEM network client=%llu bar=%u save-key ssid=%s\n", (unsigned long long)client, bar, ssid);
	system_network_job_next(server);

	/* Succeeded: the result comes once the network is joined and the key kept or put back. */
	return 0;
}

/*
 * Settles a staged key once the join was answered, or once a step before
 * its answer failed (error): the file I/O thread makes the profile
 * automatic when it worked, or puts the store back when it did not; the
 * daemon is told the saved networks changed after that, and the work ends
 * with the error.  The system bar follows its own join's answer
 * (answered, network.c), so of that only a store that could not be written
 * is its to hear; a step's failure it hears as it comes.
 */
static void
system_network_settle(
	struct kwl_server *server,
	int error,
	unsigned answered)
{
	struct system_network_wait *wait;

	/* What the work ends with: the error itself, unless the bar follows the join's answer. */
	wait = &system_state.wait;
	wait->final = error;
	if (wait->bar && answered)
		wait->final = 0;

	/* The work for the file I/O thread, which starts when the network's thread is done with the details. */
	wait->op = SYSTEM_KEY_ROLLBACK;
	if (error == 0)
		wait->op = SYSTEM_KEY_COMMIT;
	wait->after = 1U;
	wait->request = KL_BACKEND_NETWORK_REQUEST_NONE;
	wait->stage = SYSTEM_NETWORK_QUEUED;
	printf("KWL SYSTEM network key settle ssid=%s error=%d op=%u\n", wait->ssid, error, wait->op);
	system_network_job_next(server);
}

/*
 * Removes the saved key of a network the system bar joined and the network
 * refused for it: on the file I/O thread, then the daemon is told the saved
 * networks changed.  The bar says the refusal itself (network.c).
 */
static void
system_network_refused(
	struct kwl_server *server,
	const char *ssid)
{
	struct system_network_wait *wait;

	/* The work: a rollback with the record of a network that was not saved is a removal. */
	wait = &system_state.wait;
	memset(wait, 0, sizeof(*wait));
	wait->stage = SYSTEM_NETWORK_QUEUED;
	wait->request = KL_BACKEND_NETWORK_REQUEST_NONE;
	wait->op = SYSTEM_KEY_ROLLBACK;
	wait->after = 1U;
	wait->bar = 1U;
	(void)snprintf(wait->ssid, sizeof(wait->ssid), "%s", ssid);
	printf("KWL SYSTEM network key refused ssid=%s\n", wait->ssid);
	system_network_job_next(server);
}

/* Asks the network's thread for the details for an object; it hears them before its result. */
static uint32_t
system_network_details(
	struct kwl_object *object,
	uint32_t number)
{
	struct system_details_wait *waiting;

	/* Room for one more. */
	if (system_state.details_count >= SYSTEM_DETAILS_WAITING)
		return KL_SYSTEM_RESULT_BUSY;

	/* The object waits for the next reading. */
	waiting = &system_state.details[system_state.details_count];
	waiting->client = object->client->number;
	waiting->object = object->id;
	waiting->number = number;
	system_state.details_count++;
	system_network_job_next(object->client->server);

	/* Succeeded: the details and the result come later. */
	return KL_SYSTEM_RESULT_OK;
}

/*
 * Sends a step of a saved key (the saved networks told, or the join); one
 * the system bar's request holds up is sent again when that request is
 * done (kwl_system_network_free).
 */
static void
system_network_step(
	struct kwl_server *server,
	unsigned request)
{
	struct system_network_wait *wait;
	struct kl_backend_network *watch;
	const char *named;
	int error;

	/* The daemon's watch; it does not go while the compositor runs. */
	wait = &system_state.wait;
	watch = kwl_network_watch();
	if (watch == NULL) {
		system_network_step_failed(server, ENODEV);
		return;
	}

	/* The step; a join names the network. */
	named = NULL;
	if (request == KL_BACKEND_NETWORK_REQUEST_JOIN)
		named = wait->ssid;
	error = kl_backend_network_request(watch, request, named);

	/* Held up by the system bar's request: sent again when it is done. */
	if (error == EBUSY) {
		wait->stage = SYSTEM_NETWORK_RETRY;
		wait->request = request;
		return;
	}

	/* A step that could not be sent ends the work. */
	printf("KWL SYSTEM network step request=%u ssid=%s error=%d\n", request, wait->ssid, error);
	if (error != 0) {
		system_network_step_failed(server, error);
		return;
	}

	/* Its answer is waited for. */
	wait->request = request;
	wait->stage = SYSTEM_NETWORK_JOINING;
	if (request == KL_BACKEND_NETWORK_REQUEST_PROFILES)
		wait->stage = SYSTEM_NETWORK_PROFILES;
}

/*
 * Ends the work when a step could not be sent: with the step's error, or,
 * once the join is settled (the store is already changed), with what the
 * work had come to.  A key that was staged is put back first.
 */
static void
system_network_step_failed(
	struct kwl_server *server,
	int error)
{
	struct system_network_wait *wait;

	/* A join that was settled keeps its own result. */
	wait = &system_state.wait;
	if (wait->after)
		error = wait->final;

	/* A key that was staged is not left in the store: it is put back, and the work ends after that. */
	if (!wait->after && wait->staged) {
		system_network_settle(server, error, 0U);
		return;
	}
	system_network_finish(server, error);
}

/* Tells a new network object the state, the scan and a done. */
static void
system_network_snapshot(
	struct kwl_object *object)
{
	/* The state and the scan, then the done that makes them one state. */
	system_network_state(object);
	system_network_scan(object);
	system_done(object, KL_SYSTEM_NETWORK_EVENT_DONE);
}

/* Sends what of the network changed: the state, the scan, or both. */
static void
system_network_change(
	struct kwl_object *object)
{
	/* The state. */
	if ((system_state.network_changed & KL_BACKEND_NETWORK_CHANGED_STATE) != 0U)
		system_network_state(object);

	/* The scan. */
	if ((system_state.network_changed & KL_BACKEND_NETWORK_CHANGED_SCAN) != 0U)
		system_network_scan(object);
}

/* Sends the network's state. */
static void
system_network_state(
	struct kwl_object *object)
{
	struct kl_backend_network_state state;
	unsigned char payload[SYSTEM_EVENT_MAX];
	size_t offset;

	/* The state as network.c's watch last reported it. */
	kwl_network_state(&state);

	/* reachable, connected, kind, interface, wired, wifi, wifi_interface, ssid. */
	offset = system_put_word(payload, 0U, state.reachable);
	offset = system_put_word(payload, offset, state.connected);
	offset = system_put_word(payload, offset, state.kind);
	offset = system_put_string(payload, offset, state.interface);
	offset = system_put_string(payload, offset, state.wired);
	offset = system_put_word(payload, offset, state.wifi);
	offset = system_put_string(payload, offset, state.wifi_interface);
	offset = system_put_string(payload, offset, state.ssid);
	(void)kwl_emit(object->client, object->id, KL_SYSTEM_NETWORK_EVENT_STATE, payload, offset);
}

/* Sends the networks of the last scan and the end of the list. */
static void
system_network_scan(
	struct kwl_object *object)
{
	struct kl_backend_network_ap aps[KL_BACKEND_NETWORK_SCAN_MAX];
	unsigned char payload[SYSTEM_EVENT_MAX];
	size_t offset;
	size_t count;
	size_t index;

	/* The scan as network.c's watch last reported it. */
	count = kwl_network_scan(aps, KL_BACKEND_NETWORK_SCAN_MAX);

	/* Each network: ssid, rssi, secured. */
	for (index = 0; index < count; index++) {
		offset = system_put_string(payload, 0U, aps[index].ssid);
		offset = system_put_word(payload, offset, (uint32_t)aps[index].rssi);
		offset = system_put_word(payload, offset, aps[index].secured);
		(void)kwl_emit(object->client, object->id, KL_SYSTEM_NETWORK_EVENT_ACCESS_POINT, payload, offset);
	}

	/* The end of the list. */
	(void)kwl_emit(object->client, object->id, KL_SYSTEM_NETWORK_EVENT_SCAN_DONE, NULL, 0U);
}

/* Sends the details the thread read: the interfaces, the DNS servers, the saved networks and the end. */
static void
system_network_details_send(
	struct kwl_object *object)
{
	const struct kl_backend_network_link *link;
	const struct system_details *job;
	unsigned char payload[SYSTEM_EVENT_MAX];
	char hardware[18];
	uint32_t flags;
	size_t offset;
	size_t index;

	/* Each interface. */
	job = &system_state.details_read;
	for (index = 0; index < job->link_count && index < KL_BACKEND_NETWORK_LINKS_MAX; index++) {
		/* Its flags and its hardware address as text. */
		link = &job->links[index];
		flags = 0U;
		if (link->up)
			flags |= KL_SYSTEM_LINK_UP;
		if (link->running)
			flags |= KL_SYSTEM_LINK_RUNNING;
		if (link->loopback)
			flags |= KL_SYSTEM_LINK_LOOPBACK;
		if (link->wireless)
			flags |= KL_SYSTEM_LINK_WIRELESS;
		(void)snprintf(hardware, sizeof(hardware), "%02x:%02x:%02x:%02x:%02x:%02x", link->hardware[0], link->hardware[1], link->hardware[2], link->hardware[3], link->hardware[4], link->hardware[5]);

		/* name, flags, address, netmask, hardware, mtu, and the bytes received and sent in halves. */
		offset = system_put_string(payload, 0U, link->name);
		offset = system_put_word(payload, offset, flags);
		offset = system_put_string(payload, offset, link->address);
		offset = system_put_string(payload, offset, link->netmask);
		offset = system_put_string(payload, offset, hardware);
		offset = system_put_word(payload, offset, link->mtu);
		offset = system_put_word(payload, offset, (uint32_t)(link->received_bytes >> 32));
		offset = system_put_word(payload, offset, (uint32_t)link->received_bytes);
		offset = system_put_word(payload, offset, (uint32_t)(link->sent_bytes >> 32));
		offset = system_put_word(payload, offset, (uint32_t)link->sent_bytes);
		(void)kwl_emit(object->client, object->id, KL_SYSTEM_NETWORK_EVENT_LINK, payload, offset);

		/* A wired one's configuration, to a client that knows it (since version 6, ws089-p022). */
		if (object->version >= KL_SYSTEM_NETWORK_SINCE_WIRED && link->wired_mode != KL_BACKEND_WIRED_UNKNOWN) {
			offset = system_put_string(payload, 0U, link->name);
			offset = system_put_word(payload, offset, link->wired_mode);
			offset = system_put_string(payload, offset, link->router);
			(void)kwl_emit(object->client, object->id, KL_SYSTEM_NETWORK_EVENT_WIRED, payload, offset);
		}

		/* Its link's speed, when known, to a client that knows it (since version 12, BUG-222). */
		if (object->version >= KL_SYSTEM_NETWORK_SINCE_LINK_SPEED && link->link_mbps != 0U) {
			offset = system_put_string(payload, 0U, link->name);
			offset = system_put_word(payload, offset, link->link_mbps);
			(void)kwl_emit(object->client, object->id, KL_SYSTEM_NETWORK_EVENT_LINK_SPEED, payload, offset);
		}

		/* Its IPv6 addresses and the router of its IPv6 default route, to a client that knows them (since version 35). */
		if (object->version >= KL_SYSTEM_NETWORK_SINCE_INET6)
			system_network_inet6_send(object, link);
	}

	/* Each DNS server. */
	for (index = 0; index < job->dns_count && index < KL_BACKEND_NETWORK_DNS_MAX; index++) {
		offset = system_put_string(payload, 0U, job->dns[index]);
		(void)kwl_emit(object->client, object->id, KL_SYSTEM_NETWORK_EVENT_DNS, payload, offset);
	}

	/* Each saved network. */
	for (index = 0; index < job->saved_count && index < KL_BACKEND_NETWORK_SCAN_MAX; index++) {
		offset = system_put_string(payload, 0U, job->saved[index]);
		(void)kwl_emit(object->client, object->id, KL_SYSTEM_NETWORK_EVENT_SAVED, payload, offset);
	}

	/* The end of the details. */
	(void)kwl_emit(object->client, object->id, KL_SYSTEM_NETWORK_EVENT_DETAILS_DONE, NULL, 0U);
}

/* Sends an interface's IPv6 addresses, one event each, and the router of its IPv6 default route when it has one. */
static void
system_network_inet6_send(
	struct kwl_object *object,
	const struct kl_backend_network_link *link)
{
	unsigned char payload[SYSTEM_EVENT_MAX];
	size_t offset;
	unsigned index;

	/* Each address, as the backend read them. */
	for (index = 0; index < link->inet6_count && index < KL_BACKEND_NETWORK_INET6_COUNT; index++) {
		offset = system_put_string(payload, 0U, link->name);
		offset = system_put_string(payload, offset, link->inet6[index]);
		(void)kwl_emit(object->client, object->id, KL_SYSTEM_NETWORK_EVENT_LINK_INET6, payload, offset);
	}

	/* The router, when there is one. */
	if (link->router6[0] != '\0') {
		offset = system_put_string(payload, 0U, link->name);
		offset = system_put_string(payload, offset, link->router6);
		(void)kwl_emit(object->client, object->id, KL_SYSTEM_NETWORK_EVENT_LINK_ROUTER6, payload, offset);
	}
}

/*
 * Ends the network work waiting with an errno value: the asking object's
 * result if it is still there, or the system bar told of a failure; then
 * makes room for the next.
 */
static void
system_network_finish(
	struct kwl_server *server,
	int error)
{
	struct system_network_wait *wait;
	struct kwl_object *object;

	/* The bar hears only a failure (its join's answer is its own, kwl_system_network_done). */
	wait = &system_state.wait;
	if (wait->bar) {
		if (error != 0)
			kwl_network_key_failed(server, wait->ssid, error);
	} else {
		/* The asking object's result (nothing of the network is kept by the compositor: saved follows applied). */
		object = system_network_object(server, wait->client, wait->object);
		if (object != NULL && wait->request == KL_BACKEND_NETWORK_REQUEST_WIRED)
			system_result(object, KL_SYSTEM_NETWORK_EVENT_RESULT, wait->number, system_result_of(error));
		else if (object != NULL)
			system_result(object, KL_SYSTEM_NETWORK_EVENT_RESULT, wait->number, system_network_result_of(error));
	}

	/* Nothing waits any more, and no key stays. */
	system_wipe(wait->key, sizeof(wait->key));
	system_wipe(wait->undo.key, sizeof(wait->undo.key));
	memset(wait, 0, sizeof(*wait));
}

/*
 * Starts the network's next work when no reading of the details and no
 * key's saving is under way: a key waiting first (on the file I/O thread),
 * else the details when anyone waits for them (on the device I/O thread).
 */
static void
system_network_job_next(
	struct kwl_server *server)
{
	struct system_network_wait *wait;
	int error;

	/* The details are being read, or a key saved: the files are not read and written at once. */
	wait = &system_state.wait;
	if (system_state.details_reading)
		return;
	if (wait->stage == SYSTEM_NETWORK_SAVING)
		return;

	/* A key's work waiting is given to the file I/O thread (the copy of the key here is wiped once the job has its own); a job that cannot be given ends the work. */
	if (wait->stage == SYSTEM_NETWORK_QUEUED) {
		wait->stage = SYSTEM_NETWORK_SAVING;
		error = system_key_submit(server, wait);
		system_wipe(wait->key, sizeof(wait->key));
		if (error != 0) {
			/* A key that was not made automatic is not a success. */
			if (wait->op == SYSTEM_KEY_COMMIT && wait->final == 0)
				wait->final = SYSTEM_STORE_FAILED;
			system_network_step_failed(server, error);
		}
		return;
	}

	/* Nobody waits for the details. */
	if (system_state.details_count == 0U && !system_state.details_bar)
		return;

	/* Those waiting now are the ones this reading answers. */
	memcpy(system_state.serving, system_state.details, system_state.details_count * sizeof(system_state.details[0]));
	system_state.serving_count = system_state.details_count;
	system_state.serving_bar = system_state.details_bar;
	system_state.details_count = 0U;
	system_state.details_bar = 0U;

	/* The reading. */
	system_details_read(server);
}

/*
 * Reads the details for those the reading serves: on the device I/O
 * thread, or here without it.  Without memory for the job, those served
 * wait for the next reading.
 */
static void
system_details_read(
	struct kwl_server *server)
{
	struct system_details_job *job;
	int error;

	/* The job's record; without it the objects served wait again. */
	job = calloc(1U, sizeof(*job));
	if (job == NULL) {
		memcpy(system_state.details, system_state.serving, system_state.serving_count * sizeof(system_state.serving[0]));
		system_state.details_count = system_state.serving_count;
		system_state.details_bar = system_state.serving_bar;
		system_state.serving_count = 0U;
		system_state.serving_bar = 0U;
		return;
	}

	/* The thread reads; without it, it is read here. */
	system_state.details_reading = 1U;
	error = kwl_io_device_submit(server, &job->lane, &system_details_ops, 0U);
	if (error != 0) {
		system_details_run(&job->lane);
		system_details_done(server, &job->lane);
	}
}

/* Reads the network's details on the device I/O thread. */
static void
system_details_run(
	struct kwl_lane_job *lane_job)
{
	struct system_details_job *job;
	size_t count;

	/* The interfaces, the DNS servers and the saved networks. */
	job = (struct system_details_job *)lane_job;
	count = kl_backend_network_get_links(job->read.links, KL_BACKEND_NETWORK_LINKS_MAX);
	job->read.link_count = count;
	count = kl_backend_network_get_dns(job->read.dns, KL_BACKEND_NETWORK_DNS_MAX);
	job->read.dns_count = count;
	count = kl_backend_network_get_saved(job->read.saved, KL_BACKEND_NETWORK_SCAN_MAX);
	job->read.saved_count = count;
}

/* Takes a reading of the details, on the event loop's thread: sent to everyone it answers. */
static void
system_details_done(
	void *context,
	struct kwl_lane_job *lane_job)
{
	struct system_details_job *job;

	/* The last reading from now on, and the next work may start. */
	job = (struct system_details_job *)lane_job;
	system_state.details_read = job->read;
	system_state.details_reading = 0U;
	free(job);

	/* Succeeded: the details go to everyone the reading answers. */
	system_details_take(context);
}

/* Frees a reading that did not run (the thread stopped at the end). */
static void
system_details_drop(
	struct kwl_lane_job *lane_job)
{
	/* Nothing was read; the event loop has ended. */
	system_state.details_reading = 0U;
	free(lane_job);
}

/* Sends a finished reading of the details to each object it answers, with its result, and the saved networks to the bar. */
static void
system_details_take(
	struct kwl_server *server)
{
	const struct system_details_wait *waiting;
	struct system_details *job;
	struct kwl_object *object;
	size_t count;
	unsigned index;

	/* Each object still there: the details, then its result. */
	job = &system_state.details_read;
	for (index = 0; index < system_state.serving_count; index++) {
		waiting = &system_state.serving[index];
		object = system_network_object(server, waiting->client, waiting->object);
		if (object == NULL)
			continue;
		system_network_details_send(object);
		system_result(object, KL_SYSTEM_NETWORK_EVENT_RESULT, waiting->number, KL_SYSTEM_RESULT_OK);
	}

	/* The reading answered them all. */
	system_state.serving_count = 0U;

	/* The bar's saved networks. */
	if (system_state.serving_bar) {
		system_state.serving_bar = 0U;
		count = job->saved_count;
		if (count > KL_BACKEND_NETWORK_SCAN_MAX)
			count = KL_BACKEND_NETWORK_SCAN_MAX;
		kwl_network_saved(server, job->saved, count);

		/* The interfaces and the DNS servers, for the bar's details (network.c, ws099-p032). */
		kwl_network_details(server, job->links, job->link_count, (const char (*)[KL_BACKEND_NETWORK_ADDRESS_MAX])job->dns,
				    job->dns_count);
	}
}

/* Takes a read of the power, on the event loop's thread, and tells every power object the first state and each change. */
static void
system_power_done(
	void *context,
	struct kwl_lane_job *lane_job)
{
	struct system_power_job *job;
	struct kwl_server *server;
	int differs;
	int first;

	/* The next read may start. */
	server = context;
	job = (struct system_power_job *)lane_job;
	system_state.power_reading = 0U;

	/* The first read is the first state, which every power object waits for. */
	first = 0;
	if (!system_state.power_read)
		first = 1;

	/* A state that could not be read keeps the last one; a first one that could not says nothing is known. */
	if (job->error != 0 && !first) {
		free(job);
		return;
	}
	if (job->error != 0) {
		memset(&job->power, 0, sizeof(job->power));
		job->power.source = KL_BACKEND_POWER_SOURCE_UNKNOWN;
		job->power.percent = -1;
	}

	/* Told the first time, then only when it changed. */
	differs = memcmp(&job->power, &system_state.power, sizeof(job->power));
	system_state.power = job->power;
	system_state.power_read = 1U;
	free(job);
	if (differs != 0 || first)
		system_tell(server, KWL_SYSTEM_POWER, system_power_state, KL_SYSTEM_POWER_EVENT_DONE);
}

/* Reads the power's state on the device I/O thread. */
static void
system_power_run(
	struct kwl_lane_job *lane_job)
{
	struct system_power_job *job;
	int error;

	/* The backend's state of the power. */
	job = (struct system_power_job *)lane_job;
	memset(&job->power, 0, sizeof(job->power));
	error = kl_backend_power_get_state(job->backend, &job->power);
	job->error = error;
}

/* Frees a read that did not run (the thread stopped at the end). */
static void
system_power_drop(
	struct kwl_lane_job *lane_job)
{
	/* Nothing was read; the event loop has ended. */
	system_state.power_reading = 0U;
	free(lane_job);
}

/*
 * The power changed (backend-host.c, ws132-p003): the clients' state is
 * read again at the next tick, after any read under way.
 */
void
kwl_system_power_changed(
	struct kwl_server *server)
{
	/* The next tick reads. */
	(void)server;
	system_state.power_again = 1U;
}

/* Starts reading the power's state on the device I/O thread (here without it), unless a read is under way. */
static void
system_power_read(
	struct kwl_server *server)
{
	struct system_power_job *job;
	int error;

	/* One read at a time; the one under way answers the new object too. */
	if (system_state.power_reading)
		return;

	/* The job's record. */
	job = calloc(1U, sizeof(*job));
	if (job == NULL) {
		printf("KWL SYSTEM power read error=%d\n", ENOMEM);
		return;
	}
	job->backend = server->backend;

	/* The thread reads; without it, it is read here. */
	system_state.power_reading = 1U;
	error = kwl_io_device_submit(server, &job->lane, &system_power_ops, 0U);
	if (error != 0) {
		system_power_run(&job->lane);
		system_power_done(server, &job->lane);
	}
}

/*
 * Gives the file I/O thread a key's work (the network's wait holds the
 * operation, and the key or the record of what a stage replaced), or does
 * it here without the thread.  Without memory for the job a rollback is
 * done here at once (a key the network refused must not stay in the store);
 * the others end the work.  Returns 0 (the result comes with
 * system_key_done), or ENOMEM.
 */
static int
system_key_submit(
	struct kwl_server *server,
	struct system_network_wait *wait)
{
	struct system_key_job *job;
	struct system_key_job here;
	int error;

	/* The job's record. */
	job = calloc(1U, sizeof(*job));
	if (job == NULL) {
		/* A rollback is not given up: it is done on this thread with a record on the stack. */
		if (wait->op == SYSTEM_KEY_ROLLBACK) {
			memset(&here, 0, sizeof(here));
			here.op = wait->op;
			(void)snprintf(here.ssid, sizeof(here.ssid), "%s", wait->ssid);
			here.undo = wait->undo;
			system_key_run(&here.lane);
			system_key_taken(server, &here);
			return 0;
		}
		return ENOMEM;
	}

	/* The operation, the network, and what it needs: the job's own copy. */
	job->op = wait->op;
	(void)snprintf(job->ssid, sizeof(job->ssid), "%s", wait->ssid);
	if (wait->op == SYSTEM_KEY_STAGE)
		(void)snprintf(job->key, sizeof(job->key), "%s", wait->key);
	if (wait->op == SYSTEM_KEY_ROLLBACK)
		job->undo = wait->undo;

	/* The file I/O thread does it; without it, it is done here. */
	error = kwl_io_file_submit(server, &job->lane, &system_key_ops, 0U);
	if (error != 0) {
		system_key_run(&job->lane);
		system_key_done(server, &job->lane);
	}

	/* Succeeded: the work is done, or being done. */
	return 0;
}

/* Does a key's work on the file I/O thread, and wipes what was secret. */
static void
system_key_run(
	struct kwl_lane_job *lane_job)
{
	struct system_key_job *job;
	int error;

	/* The operation, through libkeiland-backend; the key is not needed after. */
	job = (struct system_key_job *)lane_job;
	error = EINVAL;
	switch (job->op) {
	case SYSTEM_KEY_STAGE:
		error = kl_backend_network_stage_key(job->ssid, job->key, &job->undo);
		break;
	case SYSTEM_KEY_COMMIT:
		error = kl_backend_network_commit_key(job->ssid);
		break;
	case SYSTEM_KEY_ROLLBACK:
		error = kl_backend_network_rollback_key(job->ssid, &job->undo);
		break;
	default:
		break;
	}
	job->error = error;
	system_wipe(job->key, sizeof(job->key));

	/* What a rollback was given is not needed after; what a stage replaced is kept until the job is taken. */
	if (job->op == SYSTEM_KEY_ROLLBACK)
		system_wipe(job->undo.key, sizeof(job->undo.key));
}

/*
 * Takes a key's work done, on the event loop's thread: a stage goes on to
 * tell the daemon the saved networks changed (its answer sends the join),
 * and the others end the work after telling it once more.
 */
static void
system_key_done(
	void *context,
	struct kwl_lane_job *lane_job)
{
	struct system_key_job *job;
	struct kwl_server *server;

	/* The work, then the record. */
	server = context;
	job = (struct system_key_job *)lane_job;
	system_key_taken(server, job);
	free(job);
}

/*
 * Takes a key's work done (the record is the caller's, which frees it): a
 * stage goes on to tell the daemon the saved networks changed, and the
 * others end the work after telling it once more.
 */
static void
system_key_taken(
	struct kwl_server *server,
	struct system_key_job *job)
{
	struct system_network_wait *wait;
	unsigned op;
	int error;

	/* The result, and what a stage replaced (kept in the wait); no key stays in the record. */
	wait = &system_state.wait;
	error = job->error;
	op = job->op;
	if (op == SYSTEM_KEY_STAGE && error == 0 && wait->stage == SYSTEM_NETWORK_SAVING) {
		wait->undo = job->undo;
		wait->staged = 1U;
	}
	system_wipe(job->key, sizeof(job->key));
	system_wipe(job->undo.key, sizeof(job->undo.key));

	/* The work was let go meanwhile (the compositor's end). */
	if (wait->stage != SYSTEM_NETWORK_SAVING)
		return;

	/* A key that could not be saved ends the work; the store failed, whatever its own error was. */
	printf("KWL SYSTEM network key op=%u ssid=%s error=%d by=io-file\n", op, wait->ssid, error);
	if (op == SYSTEM_KEY_STAGE) {
		/* The line the tests read since before the key moved to a thread. */
		printf("KWL SYSTEM network key saved ssid=%s error=%d by=io-file\n", wait->ssid, error);
		if (error != 0) {
			system_network_finish(server, system_key_error_of(error));
			return;
		}

		/* The line the system bar's tests read since before the key moved to a thread (network.c). */
		printf("KWL NETWORK key saved ssid=%s\n", wait->ssid);

		/* The daemon is told the saved networks changed; its answer sends the join. */
		system_network_step(server, KL_BACKEND_NETWORK_REQUEST_PROFILES);
		return;
	}

	/* A join that worked but whose key could not be made automatic is told as not saved; a rollback that failed leaves the join's own result. */
	if (op == SYSTEM_KEY_COMMIT && error != 0 && wait->final == 0)
		wait->final = SYSTEM_STORE_FAILED;

	/* The daemon is told the saved networks changed once more; its answer ends the work. */
	system_network_step(server, KL_BACKEND_NETWORK_REQUEST_PROFILES);
}

/*
 * Gives the error a key's work ends with for what the store said: a key
 * the store refused for its form (EINVAL) is that, and any other failure
 * is a store that could not be written.
 */
static int
system_key_error_of(
	int error)
{
	/* The key's own form is refused as it is. */
	if (error == EINVAL)
		return EINVAL;

	/* Anything else is the store's. */
	return SYSTEM_STORE_FAILED;
}

/* Frees a key's work that was not done (the thread stopped before it); no key stays. */
static void
system_key_drop(
	struct kwl_lane_job *lane_job)
{
	struct system_key_job *job;

	/* The key and the earlier key, then the record. */
	job = (struct system_key_job *)lane_job;
	system_wipe(job->key, sizeof(job->key));
	system_wipe(job->undo.key, sizeof(job->undo.key));
	free(job);
}

/* Sends the sound's state. */
static void
system_audio_state(
	struct kwl_object *object)
{
	struct kl_backend_audio_state state;
	uint32_t words[7];

	/* The state as volume.c has it. */
	kwl_volume_audio_state(&state);

	/* reachable, device, rate, channels, left, right, muted. */
	words[0] = state.reachable;
	words[1] = state.device;
	words[2] = state.rate;
	words[3] = state.channels;
	words[4] = state.left;
	words[5] = state.right;
	words[6] = state.muted;
	(void)kwl_emit(object->client, object->id, KL_SYSTEM_AUDIO_EVENT_STATE, words, sizeof(words));

	/* Version 2: emit each audio endpoint and the active media route. */
	if (object->version >= KL_SYSTEM_AUDIO_SINCE_DEVICES) {
		struct kl_backend_audio_endpoint endpoints[KL_BACKEND_AUDIO_ENDPOINTS_MAX];
		unsigned char payload[SYSTEM_EVENT_MAX];
		uint32_t route_words[2];
		size_t count;
		size_t index;
		size_t offset;

		count = kwl_volume_audio_endpoints(endpoints, KL_BACKEND_AUDIO_ENDPOINTS_MAX);
		for (index = 0U; index < count; index++) {
			offset = 0U;
			memcpy(payload + offset, &endpoints[index].id, 4U);
			offset += 4U;
			memcpy(payload + offset, &endpoints[index].kind, 4U);
			offset += 4U;
			memcpy(payload + offset, &endpoints[index].endpoint_class, 4U);
			offset += 4U;
			offset = system_put_string(payload, offset, endpoints[index].key);
			offset = system_put_string(payload, offset, endpoints[index].name);
			(void)kwl_emit(object->client, object->id, KL_SYSTEM_AUDIO_EVENT_DEVICE, payload, offset);
		}
		route_words[0] = state.output_id;
		route_words[1] = state.input_id;
		(void)kwl_emit(object->client, object->id, KL_SYSTEM_AUDIO_EVENT_ROUTE, route_words, sizeof(route_words));
	}

	/* Version 3: emit supported hardware formats and active flag. */
	if (object->version >= KL_SYSTEM_AUDIO_SINCE_FORMAT) {
		struct kl_backend_audio_format formats[KL_BACKEND_AUDIO_FORMATS_MAX];
		uint32_t fmt_words[4];
		size_t fmt_count;
		size_t fmt_index;

		fmt_count = kwl_volume_audio_formats(formats, KL_BACKEND_AUDIO_FORMATS_MAX);
		for (fmt_index = 0U; fmt_index < fmt_count; fmt_index++) {
			fmt_words[0] = formats[fmt_index].format;
			fmt_words[1] = formats[fmt_index].channels;
			fmt_words[2] = formats[fmt_index].rate;
			fmt_words[3] = (formats[fmt_index].format == state.format &&
			    formats[fmt_index].channels == state.channels &&
			    formats[fmt_index].rate == state.rate) ? 1U : 0U;
			(void)kwl_emit(object->client, object->id, KL_SYSTEM_AUDIO_EVENT_FORMAT,
			    fmt_words, sizeof(fmt_words));
		}
	}
}

/* Sends a devices object every volume: its ID, kind, state, name and where it is mounted, and (version 9) its file system and size. */
static void
system_devices_state(
	struct kwl_object *object)
{
	struct kl_backend_volume volumes[KL_BACKEND_VOLUMES_MAX];
	unsigned char payload[SYSTEM_EVENT_MAX];
	const char *name;
	uint32_t state;
	size_t count;
	size_t index;
	size_t offset;

	/* Each volume. */
	count = kwl_media_volumes(volumes, KL_BACKEND_VOLUMES_MAX);
	for (index = 0U; index < count; index++) {
		/* Mounted, or new (inserted and never mounted since). */
		state = 0U;
		if (volumes[index].path[0] != '\0')
			state |= KL_SYSTEM_DEVICE_MOUNTED;
		if (volumes[index].fresh != 0U)
			state |= KL_SYSTEM_DEVICE_NEW;

		/* The label is its name, the disk's name without one. */
		name = volumes[index].label;
		if (name[0] == '\0')
			name = volumes[index].id;

		/* id, kind, state, name, location. */
		offset = system_put_string(payload, 0U, volumes[index].id);
		offset = system_put_word(payload, offset, KL_SYSTEM_DEVICE_KIND_STORAGE);
		offset = system_put_word(payload, offset, state);
		offset = system_put_string(payload, offset, name);
		offset = system_put_string(payload, offset, volumes[index].path);
		(void)kwl_emit(object->client, object->id, KL_SYSTEM_DEVICES_EVENT_DEVICE, payload, offset);

		/* Since version 9 (ws132-p009): its file system and size, for the mount's confirmation. */
		if (object->version < KL_SYSTEM_DEVICES_SINCE_VOLUME)
			continue;
		offset = system_put_string(payload, 0U, volumes[index].id);
		offset = system_put_string(payload, offset, volumes[index].fs);
		offset = system_put_word(payload, offset, (uint32_t)(volumes[index].bytes >> 32));
		offset = system_put_word(payload, offset, (uint32_t)(volumes[index].bytes & 0xffffffffU));
		(void)kwl_emit(object->client, object->id, KL_SYSTEM_DEVICES_EVENT_VOLUME, payload, offset);
	}
}

/* Answers the mounts and ejects volumed has answered, to the objects still there. */
static void
system_devices_answers(
	struct kwl_server *server)
{
	struct system_devices_wait wait;
	struct kwl_object *object;
	unsigned char payload[SYSTEM_EVENT_MAX];
	char user[64];
	uint32_t request;
	unsigned index;
	size_t offset;
	int error;
	int taken;

	/* Each answer. */
	for (;;) {
		taken = kwl_media_take_result(&request, &error, user, sizeof(user));
		if (!taken)
			break;

		/* Who asked it, taken off the waiting. */
		for (index = 0U; index < system_state.devices_count; index++) {
			if (system_state.devices[index].request == request)
				break;
		}

		/* An answer nobody waits for (its object's request was never kept). */
		if (index == system_state.devices_count)
			continue;
		wait = system_state.devices[index];
		system_state.devices_count--;
		system_state.devices[index] = system_state.devices[system_state.devices_count];

		/* The object, if it is still there: the program of a busy eject (version 5), then the result. */
		object = system_devices_object(server, wait.client, wait.object);
		printf("KWL SYSTEM devices answer request=%u error=%d user=%s\n", wait.number, error, user);
		if (object == NULL)
			continue;
		if (error == EBUSY && user[0] != '\0' && object->version >= KL_SYSTEM_DEVICES_SINCE_MOUNT) {
			offset = system_put_word(payload, 0U, wait.number);
			offset = system_put_string(payload, offset, user);
			(void)kwl_emit(object->client, object->id, KL_SYSTEM_DEVICES_EVENT_BUSY, payload, offset);
		}

		/* The result. */
		system_result(object, KL_SYSTEM_DEVICES_EVENT_RESULT, wait.number, system_result_of(error));
	}
}

/* Finds a client's devices object by the client's number and the object's ID, if it is still there. */
static struct kwl_object *
system_devices_object(
	struct kwl_server *server,
	uint64_t number,
	uint32_t id)
{
	struct kwl_client *client;
	struct kwl_object *object;

	/* The client by its number, and its devices object of that ID. */
	for (client = server->clients;
	     client != NULL;
	     client = client->next) {
		if (client->number != number || client->fatal)
			continue;
		object = kwl_find(client, id);
		if (object == NULL || object->dead || object->kind != KWL_SYSTEM_DEVICES)
			return NULL;
		return object;
	}

	/* The client went. */
	return NULL;
}

/* Sends the power's state as last read (sent only after the first read). */
static void
system_power_state(
	struct kwl_object *object)
{
	const struct kl_backend_power_state *state;
	uint32_t words[4];

	/* source, percent, charging, actions. */
	state = &system_state.power;
	words[0] = state->source;
	words[1] = (uint32_t)state->percent;
	words[2] = state->charging;
	words[3] = state->actions;
	(void)kwl_emit(object->client, object->id, KL_SYSTEM_POWER_EVENT_STATE, words, sizeof(words));
}

/* Tells every live object of a kind its state and a done. */
static void
system_tell(
	struct kwl_server *server,
	enum kwl_kind kind,
	void (*tell)(struct kwl_object *object),
	uint32_t done_opcode)
{
	struct kwl_client *client;
	struct kwl_object *object;

	/* Each client that is not ending. */
	for (client = server->clients;
	     client != NULL;
	     client = client->next) {
		if (client->fatal)
			continue;

		/* Each live object of the kind: the state, then the done that makes it one state. */
		for (object = client->objects;
		     object != NULL;
		     object = object->next) {
			if (object->kind != kind || object->dead)
				continue;
			tell(object);
			system_done(object, done_opcode);
		}
	}
}

/* Finds a client's network object by the client's number and the object's ID, if it is still there. */
static struct kwl_object *
system_network_object(
	struct kwl_server *server,
	uint64_t number,
	uint32_t id)
{
	struct kwl_client *client;
	struct kwl_object *object;

	/* The object went. */
	if (id == 0U)
		return NULL;

	/* The client by its number, and its network object of that ID. */
	for (client = server->clients;
	     client != NULL;
	     client = client->next) {
		if (client->number != number || client->fatal)
			continue;
		object = kwl_find(client, id);
		if (object == NULL || object->dead || object->kind != KWL_SYSTEM_NETWORK)
			return NULL;
		return object;
	}

	/* The client went. */
	return NULL;
}

/* Answers a request; nothing of the system's is kept in a file by the compositor, so saved follows applied. */
static void
system_result(
	struct kwl_object *object,
	uint32_t opcode,
	uint32_t number,
	uint32_t applied)
{
	uint32_t words[3];

	/* request, applied, saved. */
	words[0] = number;
	words[1] = applied;
	words[2] = applied;
	(void)kwl_emit(object->client, object->id, opcode, words, sizeof(words));
	printf("KWL SYSTEM result client=%llu object=%u request=%u applied=%u\n", (unsigned long long)object->client->number, object->id, number, applied);
}

/* Sends a done with the serial of the state it closes. */
static void
system_done(
	struct kwl_object *object,
	uint32_t opcode)
{
	uint32_t serial;

	/* The next serial: each done of the extension has its own. */
	system_state.serial++;
	serial = system_state.serial;
	(void)kwl_emit(object->client, object->id, opcode, &serial, sizeof(serial));
}

/* Gives the protocol's result for an errno value. */
static uint32_t
system_result_of(
	int error)
{
	/* Each errno value the system gives. */
	switch (error) {
	case 0:
		return KL_SYSTEM_RESULT_OK;
	case EBUSY:
		return KL_SYSTEM_RESULT_BUSY;
	case EINVAL:
		return KL_SYSTEM_RESULT_INVALID;
	case EPERM:
	case EACCES:
		return KL_SYSTEM_RESULT_DENIED;
	case ENOTSUP:
		return KL_SYSTEM_RESULT_UNSUPPORTED;
	case ECANCELED:
		return KL_SYSTEM_RESULT_CANCELED;
	case ENOENT:
	case ENODEV:
	case ENOTCONN:
		return KL_SYSTEM_RESULT_UNAVAILABLE;
	default:
		break;
	}

	/* Anything else failed. */
	return KL_SYSTEM_RESULT_FAILED;
}

/*
 * Gives the protocol's result for an errno value of the network daemon,
 * which tells a join's failures apart (WS131 p011: Settings says why).
 */
static uint32_t
system_network_result_of(
	int error)
{
	uint32_t applied;

	/* The join's own failures: no key saved, the key refused, the network out of reach; and a store that could not be written. */
	switch (error) {
	case SYSTEM_STORE_FAILED:
		return KL_SYSTEM_RESULT_NOT_SAVED;
	case ENOENT:
		return KL_SYSTEM_RESULT_NO_KEY;
	case EACCES:
		return KL_SYSTEM_RESULT_REFUSED;
	case ENETUNREACH:
		return KL_SYSTEM_RESULT_UNREACHABLE;
	case ETIMEDOUT:
		return KL_SYSTEM_RESULT_TIMEOUT;
	default:
		break;
	}

	/* Every other one as for the rest of the system. */
	applied = system_result_of(error);
	return applied;
}

/* Gives the daemon's request for a client's what, or none for a what the protocol does not have. */
static unsigned
system_network_what(
	uint32_t what)
{
	/* Each request a client may make. */
	switch (what) {
	case KL_SYSTEM_NETWORK_SCAN:
		return KL_BACKEND_NETWORK_REQUEST_SCAN;
	case KL_SYSTEM_NETWORK_JOIN:
		return KL_BACKEND_NETWORK_REQUEST_JOIN;
	case KL_SYSTEM_NETWORK_DISCONNECT:
		return KL_BACKEND_NETWORK_REQUEST_DISCONNECT;
	case KL_SYSTEM_NETWORK_WIFI_ON:
		return KL_BACKEND_NETWORK_REQUEST_WIFI_ON;
	case KL_SYSTEM_NETWORK_WIFI_OFF:
		return KL_BACKEND_NETWORK_REQUEST_WIFI_OFF;
	default:
		break;
	}

	/* Not one of them (the saved networks are told only within save_key). */
	return KL_BACKEND_NETWORK_REQUEST_NONE;
}

/* Wipes a key's bytes through a volatile pointer, so the stores are not left out as dead. */
static void
system_wipe(
	char *text,
	size_t size)
{
	volatile char *byte;
	size_t index;

	/* Every byte. */
	byte = text;
	for (index = 0; index < size; index++)
		byte[index] = '\0';
}

/* Writes a word argument and gives the offset after it. */
static size_t
system_put_word(
	unsigned char *payload,
	size_t offset,
	uint32_t word)
{
	/* The word in the wire's native byte order. */
	memcpy(payload + offset, &word, sizeof(word));
	return offset + sizeof(word);
}

/* Writes a string argument and gives the offset after it. */
static size_t
system_put_string(
	unsigned char *payload,
	size_t offset,
	const char *text)
{
	uint32_t length;
	size_t padded;

	/* The length with the NUL, the bytes, and zeros to a four-byte boundary. */
	length = (uint32_t)strlen(text) + 1U;
	padded = ((size_t)length + 3U) & ~(size_t)3U;
	memcpy(payload + offset, &length, sizeof(length));
	memset(payload + offset + 4U, 0, padded);
	memcpy(payload + offset + 4U, text, length - 1U);

	/* The offset after the string. */
	return offset + 4U + padded;
}

/* Reads a string argument into an allocated copy; *next is the offset after it.  Returns 0, EPROTO or ENOMEM. */
static int
system_read_string(
	const unsigned char *bytes,
	size_t size,
	size_t offset,
	char **text,
	size_t *next)
{
	const void *inner;
	uint32_t length;
	size_t padded;
	char *copy;

	/* The length, with the NUL, within the request and the bound. */
	if (offset + 4U > size)
		return EPROTO;
	length = system_word(bytes, offset);
	if (length == 0U || length > SYSTEM_WIRE_TEXT_MAX)
		return EPROTO;
	padded = ((size_t)length + 3U) & ~(size_t)3U;
	if (offset + 4U + padded > size)
		return EPROTO;

	/* The text ends with its NUL and has no other. */
	if (bytes[offset + 4U + length - 1U] != '\0')
		return EPROTO;
	inner = memchr(bytes + offset + 4U, '\0', length - 1U);
	if (inner != NULL)
		return EPROTO;

	/* The copy. */
	copy = malloc(length);
	if (copy == NULL)
		return ENOMEM;
	memcpy(copy, bytes + offset + 4U, length);

	/* Succeeded: the text, and where the next argument starts. */
	*text = copy;
	*next = offset + 4U + padded;
	return 0;
}

/* Reads a 32-bit word of a request in the wire's native byte order. */
static uint32_t
system_word(
	const unsigned char *bytes,
	size_t offset)
{
	uint32_t word;

	/* The word. */
	memcpy(&word, bytes + offset, sizeof(word));
	return word;
}
