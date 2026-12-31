/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of a program's change of the PIN in the compositor's system
 * extension (userland/desktop/wayland/system.c): the refusals of the
 * request, who the change is said to come from, what the program and the
 * screen are told of the manager's words, sign_in before enrolled, and the
 * capability.  system.c is included, so that the test drives it as the
 * protocol's requests and the backend's callback do; the dialog, the
 * backend and the rest of the compositor the paths reach are the test's own.
 *
 * Built and run by wayland-system-change-host-test.sh.
 */

#include "userland/desktop/wayland/system.c"

#include "userland/desktop/paths.h"
#include "userland/desktop/wayland/confirm-ask.h"

/* The events one test keeps. */
#define TEST_EVENTS	64U

/* One event sent to a client: the object, the event and its payload. */
struct test_event {
	uint32_t object;
	uint32_t opcode;
	unsigned char payload[128];
	size_t size;
};

static unsigned checks;
static unsigned failures;

#define CHECK(condition) \
	do { \
		checks++; \
		if (!(condition)) { \
			failures++; \
			printf("FAIL: line %d: %s\n", __LINE__, #condition); \
		} \
	} while (0)

/* What the fakes are told to do, and what they saw. */
static struct {
	int available;
	int system_dialog;
	int bluetooth_dialog;
	int power_dialog;
	int chip;
	int begin_error;
	int change_error;
	unsigned begins;
	struct kwl_object *begin_surface;
	enum kwl_confirm_change begin_change;
	enum kwl_confirm_have begin_have;
	unsigned changes;
	unsigned origin;
	unsigned what;
	unsigned closes;
	char close_why[32];
	unsigned takes;
	unsigned take_kind;
	unsigned takes_before_events;
	struct test_event events[TEST_EVENTS];
	unsigned event_count;
	unsigned notices;
	char notice_title[128];
	char notice_body[256];
	char notice_command[128];
	unsigned notice_flags;
	uint64_t now;
} fake;

static struct kwl_server server;
static struct kwl_client client;
static struct kwl_client other_client;
static struct kwl_object account;
static struct kwl_object surface;
static struct kwl_object child;
static struct kwl_object other_surface;
static struct kwl_object manager;
static char program_settings[] = KEILAND_BINDIR "/settings";
static char program_files[] = KEILAND_BINDIR "/files";

int
kwl_emit(
	struct kwl_client *to,
	uint32_t id,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	struct test_event *event;

	(void)to;
	if (fake.event_count >= TEST_EVENTS)
		return 0;
	event = &fake.events[fake.event_count++];
	event->object = id;
	event->opcode = opcode;
	event->size = size < sizeof(event->payload) ? size : sizeof(event->payload);
	memcpy(event->payload, payload, event->size);
	return 0;
}

struct kwl_object *
kwl_find(
	struct kwl_client *of,
	uint32_t id)
{
	struct kwl_object *object;

	for (object = of->objects; object != NULL; object = object->next) {
		if (object->id == id && !object->dead)
			return object;
	}
	return NULL;
}

struct kwl_object *
kwl_key_ask_root(
	struct kwl_object *of)
{
	if (of != NULL && of->sub_parent != NULL)
		return of->sub_parent;
	return of;
}

uint64_t
kwl_milliseconds(
	void)
{
	return fake.now;
}

int
kwl_system_dialog_showing(
	void)
{
	return fake.system_dialog;
}

int
kwl_bluetooth_ask_showing(
	void)
{
	return fake.bluetooth_dialog;
}

int
kwl_power_dialog_showing(
	struct kwl_server *of)
{
	(void)of;
	return fake.power_dialog;
}

int
kwl_confirm_ask_available(
	struct kwl_server *of)
{
	(void)of;
	return fake.available;
}

int
kwl_confirm_ask_begin(
	struct kwl_server *of,
	struct kwl_object *from,
	enum kwl_confirm_change change,
	enum kwl_confirm_have have)
{
	(void)of;
	fake.begins++;
	fake.begin_surface = from;
	fake.begin_change = change;
	fake.begin_have = have;
	return fake.begin_error;
}

void
kwl_confirm_ask_take(
	struct kwl_server *of,
	const struct kl_backend_change_answer *answer)
{
	(void)of;
	fake.takes++;
	fake.take_kind = answer->kind;
	if (fake.event_count == 0U && fake.notices == 0U)
		fake.takes_before_events++;
}

void
kwl_confirm_ask_close(
	struct kwl_server *of,
	const char *why)
{
	(void)of;
	fake.closes++;
	snprintf(fake.close_why, sizeof(fake.close_why), "%s", why);
}

int
kl_backend_session_change(
	struct kl_backend *backend,
	unsigned origin,
	unsigned what)
{
	(void)backend;
	fake.changes++;
	fake.origin = origin;
	fake.what = what;
	return fake.change_error;
}

const char *
kl_tr(
	const char *english)
{
	return english;
}

uint32_t
kwl_notify_system_post(
	struct kwl_server *of,
	const char *title,
	const char *body,
	unsigned flags,
	const char *command)
{
	(void)of;
	fake.notices++;
	snprintf(fake.notice_title, sizeof(fake.notice_title), "%s", title);
	snprintf(fake.notice_body, sizeof(fake.notice_body), "%s", body);
	snprintf(fake.notice_command, sizeof(fake.notice_command), "%s", command);
	fake.notice_flags = flags;
	return 1U;
}

int
kl_backend_session_chip(
	const struct kl_backend *backend)
{
	(void)backend;
	return fake.chip;
}

int
kl_backend_account_can_administer(
	void)
{
	return 0;
}

int
kl_backend_session_managed(
	const struct kl_backend *backend)
{
	(void)backend;
	return 1;
}

int
kwl_admin_available(
	struct kwl_server *of)
{
	(void)of;
	return 0;
}

int
kwl_printers_available(
	void)
{
	return 0;
}

/* A fresh server, client, account object and focused window of Settings, pressed a moment ago. */
static void
fresh(
	void)
{
	memset(&fake, 0, sizeof(fake));
	memset(&server, 0, sizeof(server));
	memset(&client, 0, sizeof(client));
	memset(&other_client, 0, sizeof(other_client));
	memset(&account, 0, sizeof(account));
	memset(&surface, 0, sizeof(surface));
	memset(&child, 0, sizeof(child));
	memset(&other_surface, 0, sizeof(other_surface));
	memset(&system_state, 0, sizeof(system_state));
	fake.available = 1;
	fake.now = 100000U;

	server.clients = &client;
	client.next = &other_client;
	client.server = &server;
	client.number = 5U;
	client.program = program_settings;
	client.objects = &account;
	other_client.server = &server;
	other_client.number = 6U;
	other_client.objects = &other_surface;

	account.client = &client;
	account.id = 10U;
	account.kind = KWL_SYSTEM_ACCOUNT;
	account.version = 42U;
	account.next = &surface;
	surface.client = &client;
	surface.id = 20U;
	surface.kind = KWL_SURFACE;
	surface.key_pressed_ms = 99000U;
	surface.next = &child;
	child.client = &client;
	child.id = 21U;
	child.kind = KWL_SURFACE;
	child.sub_parent = &surface;
	other_surface.client = &other_client;
	other_surface.id = 30U;
	other_surface.kind = KWL_SURFACE;
	server.focus = &surface;
}

/* Sends change(number, surface_id, what) as the client's request. */
static int
change(
	uint32_t number,
	uint32_t surface_id,
	uint32_t what,
	size_t size)
{
	unsigned char bytes[16];
	uint32_t words[4];

	words[0] = number;
	words[1] = surface_id;
	words[2] = what;
	words[3] = 0U;
	memcpy(bytes, words, sizeof(bytes));
	return kwl_system_request(&account, KL_SYSTEM_ACCOUNT_CHANGE, bytes, size);
}

/* The nth event's word at index. */
static uint32_t
word(
	unsigned event,
	unsigned index)
{
	uint32_t value;

	memcpy(&value, fake.events[event].payload + 4U * index, 4U);
	return value;
}

/* Tells whether one event, a result, went to the account with number and applied, and nothing else was sent. */
static int
only_result(
	uint32_t number,
	uint32_t applied)
{
	return fake.event_count == 1U && fake.events[0].object == 10U && fake.events[0].opcode == KL_SYSTEM_ACCOUNT_EVENT_RESULT &&
	    word(0U, 0U) == number && word(0U, 1U) == applied;
}

/* Sends the manager's word about the change. */
static void
manager_says(
	unsigned kind,
	int error,
	const char *reason)
{
	struct kl_backend_change_answer answer;

	memset(&answer, 0, sizeof(answer));
	answer.kind = kind;
	answer.id = 7U;
	answer.error = error;
	answer.reason = reason;
	kwl_backend_session_change(&server, &answer);
}

/* A change asked and passed on, whose events are dropped. */
static void
asked(
	void)
{
	int error;

	error = change(77U, 20U, KL_SYSTEM_CHANGE_SET_PIN, 12U);
	CHECK(error == 0);
	CHECK(fake.event_count == 0U);
	CHECK(fake.changes == 1U);
}

/* The refusals, in their order. */
static void
test_refusals(
	void)
{
	static const uint32_t bad_whats[] = { 0U, 4U };
	size_t index;
	int error;

	/* A request of an older object, or of another size, ends the client. */
	fresh();
	account.version = 41U;
	error = change(1U, 20U, KL_SYSTEM_CHANGE_SET_PIN, 12U);
	CHECK(error == EPROTO);
	CHECK(fake.event_count == 0U && fake.changes == 0U);
	fresh();
	error = change(1U, 20U, KL_SYSTEM_CHANGE_SET_PIN, 8U);
	CHECK(error == EPROTO);
	error = change(1U, 20U, KL_SYSTEM_CHANGE_SET_PIN, 16U);
	CHECK(error == EPROTO);

	/* No dialog here. */
	fresh();
	fake.available = 0;
	server.locked = 1U;
	error = change(2U, 20U, 9U, 12U);
	CHECK(error == 0);
	CHECK(only_result(2U, KL_SYSTEM_RESULT_UNSUPPORTED));
	CHECK(fake.begins == 0U && fake.changes == 0U);

	/* A change that is none. */
	for (index = 0U; index < 2U; index++) {
		fresh();
		server.locked = 1U;
		error = change(3U, 20U, bad_whats[index], 12U);
		CHECK(error == 0);
		CHECK(only_result(3U, KL_SYSTEM_RESULT_INVALID));
	}

	/* The locked screen and the dialogs. */
	for (index = 0U; index < 4U; index++) {
		fresh();
		server.locked = index == 0U;
		fake.system_dialog = index == 1U;
		fake.bluetooth_dialog = index == 2U;
		fake.power_dialog = index == 3U;
		error = change(4U, 0U, KL_SYSTEM_CHANGE_SET_PIN, 12U);
		CHECK(error == 0);
		CHECK(only_result(4U, KL_SYSTEM_RESULT_BUSY));
		CHECK(fake.begins == 0U && fake.changes == 0U);
	}

	/* A change that is not over. */
	fresh();
	asked();
	error = change(5U, 20U, KL_SYSTEM_CHANGE_SET_PIN, 12U);
	CHECK(error == 0);
	CHECK(only_result(5U, KL_SYSTEM_RESULT_BUSY));
	CHECK(fake.changes == 1U);

	/* The window: none, not there, not a surface, another client's. */
	for (index = 0U; index < 4U; index++) {
		static const uint32_t surfaces[] = { 0U, 99U, 10U, 30U };

		fresh();
		error = change(6U, surfaces[index], KL_SYSTEM_CHANGE_SET_PIN, 12U);
		CHECK(error == 0);
		CHECK(only_result(6U, KL_SYSTEM_RESULT_INVALID));
		CHECK(fake.begins == 0U && fake.changes == 0U);
	}

	/* The keyboard elsewhere, or nowhere. */
	fresh();
	server.focus = NULL;
	error = change(6U, 20U, KL_SYSTEM_CHANGE_SET_PIN, 12U);
	CHECK(error == 0);
	CHECK(only_result(6U, KL_SYSTEM_RESULT_INVALID));
	fresh();
	server.focus = &other_surface;
	error = change(6U, 20U, KL_SYSTEM_CHANGE_SET_PIN, 12U);
	CHECK(error == 0);
	CHECK(only_result(6U, KL_SYSTEM_RESULT_INVALID));
	CHECK(fake.begins == 0U);

	/* Another window of the same program with the keyboard is the same person's. */
	fresh();
	server.focus = &child;
	error = change(6U, 20U, KL_SYSTEM_CHANGE_SET_PIN, 12U);
	CHECK(error == 0);
	CHECK(fake.event_count == 0U && fake.changes == 1U);

	/* The dialog or the manager refuses. */
	fresh();
	fake.begin_error = EBUSY;
	error = change(7U, 20U, KL_SYSTEM_CHANGE_SET_PIN, 12U);
	CHECK(error == 0);
	CHECK(only_result(7U, KL_SYSTEM_RESULT_BUSY));
	CHECK(fake.changes == 0U && fake.closes == 0U);
	fresh();
	fake.change_error = ENOTSUP;
	error = change(8U, 20U, KL_SYSTEM_CHANGE_SET_PIN, 12U);
	CHECK(error == 0);
	CHECK(only_result(8U, KL_SYSTEM_RESULT_UNSUPPORTED));
	CHECK(fake.closes == 1U && strcmp(fake.close_why, "start") == 0);
	fake.change_error = 0;
	fake.event_count = 0U;
	error = change(9U, 20U, KL_SYSTEM_CHANGE_SET_PIN, 12U);
	CHECK(error == 0);
	CHECK(fake.event_count == 0U);
}

/* What the dialog and the manager are told. */
static void
test_passed(
	void)
{
	static const struct {
		uint32_t what;
		unsigned backend_what;
		enum kwl_confirm_change change;
	} changes[] = {
		{ KL_SYSTEM_CHANGE_SET_PIN, KL_BACKEND_CHANGE_PIN, KWL_CONFIRM_CHANGE_PIN },
		{ KL_SYSTEM_CHANGE_SET_SECURE_PIN, KL_BACKEND_CHANGE_SECURE_PIN, KWL_CONFIRM_CHANGE_SECURE_PIN },
		{ KL_SYSTEM_CHANGE_RENEW_SECURE_PIN, KL_BACKEND_CHANGE_SECURE_PIN_CHANGED, KWL_CONFIRM_CHANGE_SECURE_PIN }
	};
	size_t index;
	int error;

	/* Each change, without a PIN, with a PIN and with a Secure PIN there. */
	for (index = 0U; index < 9U; index++) {
		static const unsigned pins[] = { KL_BACKEND_PIN_NONE, KL_BACKEND_PIN_SET, KL_BACKEND_PIN_SECURE };
		static const enum kwl_confirm_have haves[] = { KWL_CONFIRM_HAVE_NONE, KWL_CONFIRM_HAVE_PIN, KWL_CONFIRM_HAVE_SECURE_PIN };

		fresh();
		system_state.enrolled_known = 1U;
		system_state.enrolled_pin = pins[index / 3U];
		error = change(11U, 20U, changes[index % 3U].what, 12U);
		CHECK(error == 0);
		CHECK(fake.event_count == 0U);
		CHECK(fake.begins == 1U && fake.begin_surface == &surface);
		CHECK(fake.begin_change == changes[index % 3U].change);
		CHECK(fake.begin_have == haves[index / 3U]);
		CHECK(fake.changes == 1U && fake.what == changes[index % 3U].backend_what);
		CHECK(fake.origin == KL_BACKEND_ORIGIN_PERSON);
	}

	/* Another program, or one unknown. */
	for (index = 0U; index < 2U; index++) {
		fresh();
		client.program = index == 0U ? program_files : NULL;
		surface.key_pressed_ms = 0U;
		error = change(12U, 20U, KL_SYSTEM_CHANGE_SET_PIN, 12U);
		CHECK(error == 0);
		CHECK(fake.origin == KL_BACKEND_ORIGIN_OTHER_PROGRAM);
	}

	/* Nobody pressed there, or longer than ten seconds ago. */
	fresh();
	surface.key_pressed_ms = 0U;
	error = change(13U, 20U, KL_SYSTEM_CHANGE_SET_PIN, 12U);
	CHECK(error == 0 && fake.origin == KL_BACKEND_ORIGIN_STALE);
	fresh();
	surface.key_pressed_ms = 89999U;
	error = change(13U, 20U, KL_SYSTEM_CHANGE_SET_PIN, 12U);
	CHECK(error == 0 && fake.origin == KL_BACKEND_ORIGIN_STALE);
	fresh();
	surface.key_pressed_ms = 90000U;
	error = change(13U, 20U, KL_SYSTEM_CHANGE_SET_PIN, 12U);
	CHECK(error == 0 && fake.origin == KL_BACKEND_ORIGIN_PERSON);

	/* A sub-surface's press is its window's. */
	fresh();
	child.key_pressed_ms = 0U;
	error = change(13U, 21U, KL_SYSTEM_CHANGE_SET_PIN, 12U);
	CHECK(error == 0 && fake.origin == KL_BACKEND_ORIGIN_PERSON);
}

/* What the program and the screen hear of the manager's words. */
static void
test_answered(
	void)
{
	static const struct {
		int error;
		uint32_t applied;
	} failed[] = {
		{ ECANCELED, KL_SYSTEM_RESULT_CANCELED },
		{ EBUSY, KL_SYSTEM_RESULT_BUSY },
		{ EIO, KL_SYSTEM_RESULT_FAILED },
		{ EPIPE, KL_SYSTEM_RESULT_FAILED }
	};
	static const unsigned questions[] = { KL_BACKEND_CHANGE_ASK, KL_BACKEND_CHANGE_AGAIN, KL_BACKEND_CHANGE_NEED };
	uint32_t length;
	size_t index;
	int error;

	/* Questions are the dialog's alone. */
	fresh();
	asked();
	for (index = 0U; index < 3U; index++)
		manager_says(questions[index], 0, "bad-secret");
	CHECK(fake.takes == 3U && fake.take_kind == KL_BACKEND_CHANGE_NEED);
	CHECK(fake.event_count == 0U && fake.notices == 0U);
	CHECK(system_state.enrolled_wanted == 0U);

	/* Changed: the dialog first, then the result and the notice. */
	manager_says(KL_BACKEND_CHANGE_DONE, 0, "");
	CHECK(fake.takes == 4U && fake.takes_before_events == 4U);
	CHECK(only_result(77U, KL_SYSTEM_RESULT_OK));
	CHECK(system_state.enrolled_wanted == 1U);
	CHECK(fake.notices == 1U && fake.notice_flags == 0U);
	CHECK(strcmp(fake.notice_title, "The PIN was set") == 0);
	CHECK(strcmp(fake.notice_body, "If this was not you, look at Sign-in in Settings.") == 0);
	CHECK(strcmp(fake.notice_command, KEILAND_BINDIR "/settings security-keys") == 0);

	/* Once over, another may be asked. */
	fake.event_count = 0U;
	error = change(78U, 20U, KL_SYSTEM_CHANGE_SET_PIN, 12U);
	CHECK(error == 0 && fake.event_count == 0U && fake.changes == 2U);

	/* Refused: the word, then the result. */
	manager_says(KL_BACKEND_CHANGE_FAILED, EACCES, "bad-secret");
	CHECK(fake.event_count == 2U);
	CHECK(fake.events[0].opcode == KL_SYSTEM_ACCOUNT_EVENT_REFUSED && word(0U, 0U) == 78U);
	memcpy(&length, fake.events[0].payload + 4, 4U);
	CHECK(length == sizeof("bad-secret") && memcmp(fake.events[0].payload + 8, "bad-secret", sizeof("bad-secret")) == 0);
	CHECK(fake.events[1].opcode == KL_SYSTEM_ACCOUNT_EVENT_RESULT && word(1U, 0U) == 78U && word(1U, 1U) == KL_SYSTEM_RESULT_DENIED);
	CHECK(fake.notices == 1U);

	/* The other ends say no word. */
	for (index = 0U; index < sizeof(failed) / sizeof(failed[0]); index++) {
		fresh();
		asked();
		manager_says(KL_BACKEND_CHANGE_FAILED, failed[index].error, "canceled");
		CHECK(only_result(77U, failed[index].applied));
		CHECK(system_state.enrolled_wanted == 1U);
		CHECK(fake.notices == 0U);
	}

	/* A Secure PIN set or set anew has its own title. */
	for (index = 0U; index < 2U; index++) {
		fresh();
		error = change(77U, 20U, index == 0U ? KL_SYSTEM_CHANGE_SET_SECURE_PIN : KL_SYSTEM_CHANGE_RENEW_SECURE_PIN, 12U);
		CHECK(error == 0);
		manager_says(KL_BACKEND_CHANGE_DONE, 0, "");
		CHECK(fake.notices == 1U);
		CHECK(strcmp(fake.notice_title, "The Secure PIN was set") == 0);
		CHECK(strcmp(fake.notice_body, "If this was not you, look at Sign-in in Settings.") == 0);
	}

	/* The program's object went: no result, but the notice and the asking again. */
	fresh();
	asked();
	account.dead = 1U;
	manager_says(KL_BACKEND_CHANGE_DONE, 0, "");
	CHECK(fake.event_count == 0U && fake.notices == 1U && system_state.enrolled_wanted == 1U);
	fresh();
	asked();
	server.clients = &other_client;
	manager_says(KL_BACKEND_CHANGE_FAILED, EACCES, "bad-secret");
	CHECK(fake.event_count == 0U && fake.notices == 0U && system_state.enrolled_wanted == 1U);
}

/* Finds the first event of opcode; returns its place or TEST_EVENTS. */
static unsigned
find_event(
	uint32_t opcode)
{
	unsigned index;

	for (index = 0U; index < fake.event_count; index++) {
		if (fake.events[index].opcode == opcode)
			return index;
	}
	return TEST_EVENTS;
}

/* sign_in before enrolled, and the capability. */
static void
test_told(
	void)
{
	unsigned sign_in;
	unsigned enrolled;
	uint32_t bits;
	unsigned index;
	int error;

	/* Without a PIN, with one and with a Secure PIN, without a chip and with one. */
	for (index = 0U; index < 6U; index++) {
		static const unsigned pins[] = { KL_BACKEND_PIN_NONE, KL_BACKEND_PIN_SET, KL_BACKEND_PIN_SECURE };
		static const uint32_t states[] = { KL_SYSTEM_PIN_NONE, KL_SYSTEM_PIN_SET, KL_SYSTEM_PIN_SECURE };

		fresh();
		fake.chip = index >= 3U;
		system_state.enrolled_known = 1U;
		system_state.enrolled_pin = pins[index % 3U];
		system_account_enrolled(&account);
		sign_in = find_event(KL_SYSTEM_ACCOUNT_EVENT_SIGN_IN);
		enrolled = find_event(KL_SYSTEM_ACCOUNT_EVENT_ENROLLED);
		CHECK(sign_in != TEST_EVENTS && enrolled != TEST_EVENTS && sign_in < enrolled);
		if (sign_in != TEST_EVENTS) {
			CHECK(fake.events[sign_in].size == 12U);
			CHECK(word(sign_in, 0U) == states[index % 3U]);
			CHECK(word(sign_in, 1U) == (index >= 3U ? 1U : 0U) && word(sign_in, 2U) == 1U);
		}

		/* The older event's word is whether a PIN is set. */
		if (enrolled != TEST_EVENTS)
			CHECK(word(enrolled, 0U) == (index % 3U != 0U ? 1U : 0U));
	}

	/* Not without the dialog, nor to an older object. */
	fresh();
	system_state.enrolled_known = 1U;
	fake.available = 0;
	system_account_enrolled(&account);
	CHECK(find_event(KL_SYSTEM_ACCOUNT_EVENT_SIGN_IN) == TEST_EVENTS);
	CHECK(find_event(KL_SYSTEM_ACCOUNT_EVENT_ENROLLED) != TEST_EVENTS);
	fresh();
	system_state.enrolled_known = 1U;
	account.version = 41U;
	system_account_enrolled(&account);
	CHECK(find_event(KL_SYSTEM_ACCOUNT_EVENT_SIGN_IN) == TEST_EVENTS);

	/* The capability: version 42 with the dialog. */
	for (index = 0U; index < 3U; index++) {
		fresh();
		manager.client = &client;
		manager.id = 40U;
		manager.version = index == 1U ? 41U : 42U;
		fake.available = index != 2U;
		error = kwl_system_bind(&manager);
		CHECK(error == 0 && fake.event_count == 1U);
		bits = word(0U, 0U);
		CHECK(((bits & KL_SYSTEM_CAPABILITY_SIGN_IN) != 0U) == (index == 0U));
	}
}

int
main(
	void)
{
	test_refusals();
	test_passed();
	test_answered();
	test_told();
	printf("wayland-system-change-host-test: %u checks, %u failed\n", checks, failures);
	return failures != 0U;
}
