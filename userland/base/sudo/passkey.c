/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * sudo's PIN and security key: with --passkey, and always for an account
 * without a password, the caller is known by the account's PIN or by a security
 * key registered for the account, checked by /usr/sbin/passkey
 * (docs/architecture/security.md, "sudo").  The PIN and the keys are those of
 * this machine, and a session over SSH asks them too.  Whatever keeps one from
 * being used says why in one line and leaves the next way: the key after the
 * PIN, the password after both, when the account has one.
 *
 * The order: the caller must be a person's account and passkey there; the
 * controlling terminal must be sudo's to read; "enrolled" says whether there
 * is a PIN, a key, and whether the account asks for the key's PIN.  The PIN is
 * read first, three tries, and checked by "auth NAME pin PIN"; an empty one
 * goes on to the key, and without a next way counts as a wrong one.  For the
 * key, its own PIN is read when the account asks for it and "auth-fido2 NAME
 * sudo PIN" asks the key, which always takes a touch and no card left lying on
 * a reader.  With -S, which only an account without a password can have here,
 * no terminal is needed: one line of standard input is the PIN, checked once,
 * and no key is asked.
 *
 * passkey is run with nothing of the caller's: its own session, root in every
 * ID, "/", standard descriptors alone, default signals and an empty
 * environment.  It must be empty: with the real and effective IDs the same
 * the kernel sees no set-user-ID program, so LD_* would reach the run-time
 * linker.  While the key is waited for, Enter gives it up, and a signal that
 * ends sudo ends passkey first.
 */

#include "userland/base/passkey/passkey.h"
#include "userland/base/sudo/sudo.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <readpassphrase.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* The program that checks a key; the host test names its own. */
#ifndef SUDO_PASSKEY_PROGRAM
#define SUDO_PASSKEY_PROGRAM		"/usr/sbin/passkey"
#endif

/* How long passkey may take to tell what is registered, and to ask the key (its own wait for a touch is 30 seconds). */
#ifndef SUDO_PASSKEY_ENROLLED_MS
#define SUDO_PASSKEY_ENROLLED_MS	10000
#endif
#ifndef SUDO_PASSKEY_KEY_MS
#define SUDO_PASSKEY_KEY_MS		35000
#endif

/* How long passkey has to end after SIGTERM before SIGKILL. */
#ifndef SUDO_PASSKEY_END_MS
#define SUDO_PASSKEY_END_MS		2000
#endif

/* The longest one wait for passkey or the terminal, and one for passkey's end. */
#define PASSKEY_SLICE_MS		100
#define PASSKEY_REAP_MS			20

/* The first user ID of a person's account; a PIN or a security key signs in no other. */
#define PASSKEY_UID_FIRST		1000U

/*
 * The room the PIN is read into, and its fewest and most bytes.  The room
 * is larger than the longest PIN so that readpassphrase, which cuts a long
 * line without a word, leaves a too long one seen as too long.
 */
#define PASSKEY_PIN_ROOM		72U
#define PASSKEY_PIN_MOST		63U
#define PASSKEY_PIN_LEAST		4U

/* What is said when passkey does not tell what is registered. */
#define PASSKEY_NOT_ENROLLED		"the PIN and the security key could not be used"

/* How many wrong tries of the account's PIN before the next way. */
#define PASSKEY_PIN_TRIES		3

/* The room of a request: the word, the name, the sudo word and the PIN. */
#define PASSKEY_REQUEST_ROOM		512U

/* The rooms of the caller's name as the terminal shows it, of the PIN's prompt and of the word of a failure. */
#define PASSKEY_NAME_ROOM		256U
#define PASSKEY_PROMPT_ROOM		384U
#define PASSKEY_WORD_ROOM		32U
#define PASSKEY_REASON_ROOM		64U

/* How a read of a secret at the terminal ended. */
#define PASSKEY_ASK_TYPED		0
#define PASSKEY_ASK_EMPTY		1
#define PASSKEY_ASK_GIVEN_UP		2	/* the prompt was given up */

/* How one run of passkey ended. */
#define PASSKEY_RUN_ANSWERED		0	/* its answer is read to its end (maybe no answer at all) */
#define PASSKEY_RUN_ENTER		1	/* Enter: the key is given up */
#define PASSKEY_RUN_NONE		2	/* it could not be run, or ran out of time */
#define PASSKEY_RUN_SIGNAL		3	/* a signal ends sudo */

/* The signals that end sudo while passkey runs, and end passkey first. */
static const int passkey_signals[] = { SIGINT, SIGQUIT, SIGHUP, SIGTERM };

#define PASSKEY_SIGNALS	(sizeof(passkey_signals) / sizeof(passkey_signals[0]))

/* The last signal that came while passkey ran, 0 for none. */
static volatile sig_atomic_t passkey_signal;

/*
 * One answer of passkey, as far as it was read.  status is its exit status
 * (-1 when it was not reaped with one), result PASSKEY_ANSWER_* of the text.
 */
struct passkey_answer {
	char text[SUDO_PASSKEY_ANSWER_MAX + 1U];
	char line[SUDO_PASSKEY_ANSWER_MAX + 1U];
	size_t length;
	int result;
	int status;
};

/* What passkey's runs answered; static for its size, one run at a time. */
static struct passkey_answer passkey_answer;

static int passkey_pin_needed(int key_pin);
static int passkey_terminal(void);
static void passkey_terminal_close(int terminal);
static int passkey_fall_back(const struct passkey_who *who, const char *reason);
static void passkey_log(struct sudo_record *record, const char *word);
static int passkey_by_pin(const struct passkey_who *who, struct sudo_record *record, int has_key);
static int passkey_by_key(const struct passkey_who *who, struct sudo_record *record, int terminal, int key_pin, char *request);
static int passkey_pin(const struct passkey_who *who, struct sudo_record *record, char *pin, size_t size, int *outcome);
static int passkey_ask(const char *prompt, int flags, struct sudo_record *record, char *secret, size_t size);
static int passkey_run(char *request, size_t length, int milliseconds, int terminal, int password, struct passkey_answer *answer);
static void passkey_child(int input, int output);
static int passkey_end(pid_t child, int end_now, uint64_t deadline);
static void passkey_kill(pid_t child, int number);
static int passkey_watch(int terminal, struct termios *saved);
static void passkey_signal_note(int number);
static void passkey_signals_hold(struct sigaction *saved, struct sigaction *stop, struct sigaction *broken);
static void passkey_signals_release(const struct sigaction *saved, const struct sigaction *stop, const struct sigaction *broken);
static uint64_t passkey_now_ms(void);

/*
 * Knows the caller by the account's PIN or a security key, the PIN first.
 */
int
passkey_authenticate(
	const struct passkey_who *who,
	struct sudo_record *record)
{
	char request[PASSKEY_REQUEST_ROOM];
	char shown[PASSKEY_NAME_ROOM];
	char word[PASSKEY_WORD_ROOM];
	char reason[PASSKEY_NAME_ROOM + 64U];
	const char *unavailable;
	const char *missing;
	int terminal;
	int outcome;
	int length;
	int key_pin;
	int has_pin;
	int has_key;
	int run;
	int executable;
	int good;

	/* What is said where passkey cannot be used at all. */
	unavailable = "--passkey is not available here";
	if (!who->password)
		unavailable = "passkey is not available here";

	/* A person's account, and the program that checks keys. */
	if (who->uid < PASSKEY_UID_FIRST) {
		outcome = passkey_fall_back(who, unavailable);
		return outcome;
	}

	/* The program that checks must be there to run. */
	executable = access(SUDO_PASSKEY_PROGRAM, X_OK);
	if (executable != 0) {
		outcome = passkey_fall_back(who, unavailable);
		return outcome;
	}

	/* The terminal the PIN and the touch are asked at, sudo's to read; -S asks at none. */
	terminal = -1;
	if (!who->from_stdin) {
		terminal = passkey_terminal();
		if (terminal < 0) {
			missing = "a terminal is required for --passkey";
			if (!who->password)
				missing = "a terminal is required to read the PIN; use -S to read it from standard input";
			outcome = passkey_fall_back(who, missing);
			return outcome;
		}
	}

	/* Whether the account has a PIN or a key, and whether it asks for the key's PIN. */
	outcome = PASSKEY_USE_PASSWORD;
	length = snprintf(request, sizeof(request), "enrolled\n%s\n", who->name);
	if (length < 0 || (size_t)length >= sizeof(request)) {
		passkey_terminal_close(terminal);
		outcome = passkey_fall_back(who, PASSKEY_NOT_ENROLLED);
		return outcome;
	}

	/* What is registered, as passkey tells it. */
	run = passkey_run(request, (size_t)length, SUDO_PASSKEY_ENROLLED_MS, -1, who->password, &passkey_answer);
	if (run == PASSKEY_RUN_SIGNAL) {
		passkey_terminal_close(terminal);
		return PASSKEY_GIVEN_UP;
	}

	/* No answer, or a refusal: the log has passkey's word. */
	if (run != PASSKEY_RUN_ANSWERED || passkey_answer.result != PASSKEY_ANSWER_OK || passkey_answer.status != 0) {
		if (run == PASSKEY_RUN_ANSWERED && passkey_answer.result == PASSKEY_ANSWER_FAIL) {
			good = passkey_reply_word(passkey_answer.line, word, sizeof(word));
			if (good)
				passkey_log(record, word);
			else
				passkey_log(record, "unknown");
		} else if (run == PASSKEY_RUN_ANSWERED) {
			passkey_log(record, "bad answer");
		} else {
			passkey_log(record, "no answer");
		}

		/* The PIN and the key cannot be used. */
		passkey_terminal_close(terminal);
		outcome = passkey_fall_back(who, PASSKEY_NOT_ENROLLED);
		return outcome;
	}

	/*
	 * What the account has that may sign in.  All of the answer is read
	 * here: the PIN's and the key's own runs write over it.
	 */
	key_pin = 0;
	has_pin = passkey_reply_pin(passkey_answer.line, who->uid);
	has_key = passkey_reply_enrolled(passkey_answer.line, who->uid, &key_pin);

	/* -S has only a PIN to give; a key is not asked without a terminal. */
	if (who->from_stdin && !has_pin) {
		(void)text_escape(who->name, shown, sizeof(shown));
		(void)snprintf(reason, sizeof(reason), "no PIN is set up for %s", shown);
		passkey_terminal_close(terminal);
		outcome = passkey_fall_back(who, reason);
		return outcome;
	}

	/* Nothing to sign in with. */
	if (!has_pin && !has_key) {
		(void)text_escape(who->name, shown, sizeof(shown));
		(void)snprintf(reason, sizeof(reason), "no PIN or security key is set up for %s", shown);
		passkey_terminal_close(terminal);
		outcome = passkey_fall_back(who, reason);
		return outcome;
	}

	/* The PIN first; the key when the PIN leaves the next way. */
	outcome = PASSKEY_USE_PASSWORD;
	if (has_pin)
		outcome = passkey_by_pin(who, record, has_key);

	/* The PIN left the next way, and there is a key to ask at the terminal. */
	if (outcome == PASSKEY_USE_PASSWORD && has_key && !who->from_stdin)
		outcome = passkey_by_key(who, record, terminal, key_pin, request);
	passkey_terminal_close(terminal);

	/* Succeeded: what the PIN or the key came to. */
	return outcome;
}

/*
 * Asks for the account's PIN, three tries, or one line of standard input with
 * -S.  Returns PASSKEY_SIGNED_PIN, PASSKEY_GIVEN_UP, or PASSKEY_USE_PASSWORD
 * for the next way: the key when there is one (has_key), else the password
 * when the account has one.
 */
static int
passkey_by_pin(
	const struct passkey_who *who,
	struct sudo_record *record,
	int has_key)
{
	char request[PASSKEY_REQUEST_ROOM];
	char pin[PASSKEY_PIN_ROOM];
	char shown[PASSKEY_NAME_ROOM];
	char prompt[PASSKEY_PROMPT_ROOM];
	char word[PASSKEY_WORD_ROOM];
	const char *next;
	int length;
	int attempt;
	int tries;
	int flags;
	int asked;
	int run;
	int differs;
	int good;

	/* Where an empty one goes: the key, else the password, else nowhere (-S asks neither). */
	next = NULL;
	if (!who->from_stdin) {
		if (has_key)
			next = "the security key";
		else if (who->password)
			next = "the password";
	}

	/* The prompt names whose PIN is asked, and where an empty one goes. */
	(void)text_escape(who->name, shown, sizeof(shown));
	if (next != NULL)
		(void)snprintf(prompt, sizeof(prompt), "[sudo] PIN for %s (empty for %s): ", shown, next);
	else
		(void)snprintf(prompt, sizeof(prompt), "[sudo] PIN for %s: ", shown);

	/* Three tries at the terminal, one line of standard input with -S. */
	tries = PASSKEY_PIN_TRIES;
	flags = RPP_ECHO_OFF | RPP_REQUIRE_TTY;
	if (who->from_stdin) {
		tries = 1;
		flags = RPP_ECHO_OFF | RPP_STDIN;
	}

	/* Each try. */
	for (attempt = 0; attempt < tries; attempt++) {
		/* A prompt given up ends sudo. */
		asked = passkey_ask(prompt, flags, record, pin, sizeof(pin));
		if (asked == PASSKEY_ASK_GIVEN_UP) {
			explicit_bzero(pin, sizeof(pin));
			return PASSKEY_GIVEN_UP;
		}

		/* An empty one goes on to the next way; with none it is no PIN. */
		if (asked == PASSKEY_ASK_EMPTY && next != NULL) {
			explicit_bzero(pin, sizeof(pin));
			return PASSKEY_USE_PASSWORD;
		}

		/* One that is not a PIN is not sent, and counts as a try. */
		good = passkey_is_pin(pin);
		if (!good) {
			explicit_bzero(pin, sizeof(pin));
			fprintf(stderr, "sudo: a PIN is four to six digits\n");
			continue;
		}

		/* The request that checks the PIN; the PIN's copy is gone with it. */
		length = snprintf(request, sizeof(request), "auth\n%s\npin\n%s\n", who->name, pin);
		explicit_bzero(pin, sizeof(pin));
		if (length < 0 || (size_t)length >= sizeof(request)) {
			explicit_bzero(request, sizeof(request));
			break;
		}

		/* passkey checks it, the request wiped once written. */
		run = passkey_run(request, (size_t)length, SUDO_PASSKEY_ENROLLED_MS, -1, who->password, &passkey_answer);
		if (run == PASSKEY_RUN_SIGNAL)
			return PASSKEY_GIVEN_UP;

		/* No answer. */
		if (run != PASSKEY_RUN_ANSWERED) {
			passkey_log(record, "no answer");
			break;
		}

		/* Signed in: the whole answer, of the caller, and passkey's success. */
		if (passkey_answer.result == PASSKEY_ANSWER_OK && passkey_answer.status == 0) {
			good = passkey_reply_signed(passkey_answer.line, who->uid);
			if (good)
				return PASSKEY_SIGNED_PIN;
		}

		/* Anything but a refusal is no answer. */
		if (passkey_answer.result != PASSKEY_ANSWER_FAIL) {
			passkey_log(record, "bad answer");
			break;
		}
		good = passkey_reply_word(passkey_answer.line, word, sizeof(word));
		if (!good) {
			passkey_log(record, "unknown");
			break;
		}
		passkey_log(record, word);

		/* A wrong PIN is asked again. */
		differs = strcmp(word, "bad-secret");
		if (differs == 0) {
			fprintf(stderr, "sudo: the PIN is wrong\n");
			continue;
		}

		/* passkey has turned the PIN off: the next way at once. */
		differs = strcmp(word, "pin-off");
		if (differs == 0) {
			fprintf(stderr, "sudo: the PIN is off after too many wrong tries\n");
			return PASSKEY_USE_PASSWORD;
		}
		break;
	}

	/* The PIN cannot be used, or the tries are used up (-S's one has said why already). */
	if (attempt < tries)
		fprintf(stderr, "sudo: the PIN could not be used\n");
	else if (!who->from_stdin)
		fprintf(stderr, "sudo: three wrong PINs\n");

	/* Succeeded in saying why: the next way. */
	return PASSKEY_USE_PASSWORD;
}

/*
 * Asks the security key: its PIN when the account asks for it, then the touch
 * at the terminal.  The request is made in request, PASSKEY_REQUEST_ROOM
 * bytes of the caller's.  Returns PASSKEY_SIGNED, PASSKEY_USE_PASSWORD or
 * PASSKEY_GIVEN_UP.
 */
static int
passkey_by_key(
	const struct passkey_who *who,
	struct sudo_record *record,
	int terminal,
	int key_pin,
	char *request)
{
	char pin[PASSKEY_PIN_ROOM];
	char word[PASSKEY_WORD_ROOM];
	const char *said;
	int outcome;
	int length;
	int asked;
	int run;
	int good;

	/* The key's PIN, when the account asks for it. */
	pin[0] = '\0';
	asked = passkey_pin_needed(key_pin);
	if (asked) {
		good = passkey_pin(who, record, pin, sizeof(pin), &outcome);
		if (!good) {
			explicit_bzero(pin, sizeof(pin));
			return outcome;
		}
	}

	/* The request that asks for the key; the PIN's copy is gone with it. */
	length = snprintf(request, PASSKEY_REQUEST_ROOM, "auth-fido2\n%s\nsudo\n%s\n", who->name, pin);
	explicit_bzero(pin, sizeof(pin));
	if (length < 0 || (size_t)length >= PASSKEY_REQUEST_ROOM) {
		explicit_bzero(request, PASSKEY_REQUEST_ROOM);
		outcome = passkey_fall_back(who, "the security key could not be used");
		return outcome;
	}

	/* The key is waited for. */
	run = passkey_run(request, (size_t)length, SUDO_PASSKEY_KEY_MS, terminal, who->password, &passkey_answer);
	if (run == PASSKEY_RUN_SIGNAL)
		return PASSKEY_GIVEN_UP;

	/* Enter: the key is given up, with nothing more said. */
	if (run == PASSKEY_RUN_ENTER)
		return PASSKEY_USE_PASSWORD;

	/* No answer in time. */
	if (run != PASSKEY_RUN_ANSWERED) {
		passkey_log(record, "no answer");
		outcome = passkey_fall_back(who, "the security key could not be used");
		return outcome;
	}

	/* Signed in: the whole answer, of the caller, and passkey's success. */
	if (passkey_answer.result == PASSKEY_ANSWER_OK && passkey_answer.status == 0) {
		good = passkey_reply_signed(passkey_answer.line, who->uid);
		if (good)
			return PASSKEY_SIGNED;
	}

	/* A refusal says why; anything else is no answer. */
	if (passkey_answer.result != PASSKEY_ANSWER_FAIL) {
		passkey_log(record, "bad answer");
		outcome = passkey_fall_back(who, "the security key could not be used");
		return outcome;
	}

	/* The word of the refusal. */
	good = passkey_reply_word(passkey_answer.line, word, sizeof(word));
	if (!good) {
		passkey_log(record, "unknown");
		outcome = passkey_fall_back(who, "the security key could not be used");
		return outcome;
	}

	/* The log has passkey's word, and the caller its meaning. */
	passkey_log(record, word);
	said = passkey_reply_reason(word);
	outcome = passkey_fall_back(who, said);

	/* Succeeded in saying why: the next way, when there is one. */
	return outcome;
}

/*
 * Whether the key's PIN is asked: the account's choice, as for the screens'
 * sign-in.  Always asking it is a change of this function alone.
 */
static int
passkey_pin_needed(
	int key_pin)
{
	/* Succeeded: what the account chose. */
	return key_pin;
}

/*
 * Opens the controlling terminal when sudo's process group is in its
 * foreground.  Returns the descriptor, or -1.
 */
static int
passkey_terminal(void)
{
	pid_t foreground;
	pid_t group;
	int descriptor;

	/* The controlling terminal, whatever standard input is. */
	descriptor = open("/dev/tty", O_RDWR | O_CLOEXEC | O_NOCTTY);
	if (descriptor < 0)
		return -1;

	/* A background process reading it would only be stopped. */
	foreground = tcgetpgrp(descriptor);
	group = getpgrp();
	if (foreground != group) {
		(void)close(descriptor);
		return -1;
	}

	/* Succeeded: the terminal. */
	return descriptor;
}

/* Closes the terminal when there is one (-S opens none). */
static void
passkey_terminal_close(
	int terminal)
{
	/* Nothing was opened for standard input's PIN. */
	if (terminal >= 0)
		(void)close(terminal);
}

/* Says why the PIN or the key is not used, and that the password is next when the account has one. */
static int
passkey_fall_back(
	const struct passkey_who *who,
	const char *reason)
{
	/* One line; the password's prompt follows, when there is one. */
	if (who->password)
		fprintf(stderr, "sudo: %s; using the password\n", reason);
	else
		fprintf(stderr, "sudo: %s\n", reason);

	/* Succeeded in saying why: the next way. */
	return PASSKEY_USE_PASSWORD;
}

/* Writes passkey's word of a PIN or a key that did not sign the caller in to the log. */
static void
passkey_log(
	struct sudo_record *record,
	const char *word)
{
	char reason[PASSKEY_REASON_ROOM];

	/* A refusal of the line so far, the word as the log's reason. */
	(void)snprintf(reason, sizeof(reason), "passkey: %s", word);
	record->refused = reason;
	record_write(record);
	record->refused = NULL;
}

/*
 * Asks for the key's PIN at the terminal.  Returns 1 with it in pin, or 0 with
 * *outcome: the next way when it is empty or cannot be a PIN, given up when the
 * prompt was.
 */
static int
passkey_pin(
	const struct passkey_who *who,
	struct sudo_record *record,
	char *pin,
	size_t size,
	int *outcome)
{
	char shown[PASSKEY_NAME_ROOM];
	char prompt[PASSKEY_PROMPT_ROOM];
	size_t length;
	size_t index;
	unsigned char byte;
	int asked;
	int bad;

	/* The prompt names whose key is asked for. */
	(void)text_escape(who->name, shown, sizeof(shown));
	if (who->password)
		(void)snprintf(prompt, sizeof(prompt), "[sudo] PIN of the security key for %s (empty for the password): ", shown);
	else
		(void)snprintf(prompt, sizeof(prompt), "[sudo] PIN of the security key for %s: ", shown);
	asked = passkey_ask(prompt, RPP_ECHO_OFF | RPP_REQUIRE_TTY, record, pin, size);
	if (asked == PASSKEY_ASK_GIVEN_UP) {
		*outcome = PASSKEY_GIVEN_UP;
		return 0;
	}

	/* An empty one goes on to the next way. */
	if (asked == PASSKEY_ASK_EMPTY) {
		*outcome = PASSKEY_USE_PASSWORD;
		return 0;
	}

	/* Its length. */
	length = strlen(pin);

	/* Too short, too long or with a control character: not sent to the key. */
	bad = 0;
	if (length < PASSKEY_PIN_LEAST || length > PASSKEY_PIN_MOST)
		bad = 1;

	/* A control character is no PIN's. */
	for (index = 0U; index < length; index++) {
		byte = (unsigned char)pin[index];
		if (byte < 0x20U || byte == 0x7fU)
			bad = 1;
	}

	/* Such a PIN is not the key's to try. */
	if (bad) {
		*outcome = passkey_fall_back(who, "the security key could not be used");
		return 0;
	}

	/* Succeeded: a PIN to send. */
	return 1;
}

/*
 * Reads a secret with readpassphrase's flags: at the terminal, echo off, or
 * with -S from one line of standard input.  Returns PASSKEY_ASK_*; a prompt
 * given up ends sudo, as the password's does, and is written to the log.
 */
static int
passkey_ask(
	const char *prompt,
	int flags,
	struct sudo_record *record,
	char *secret,
	size_t size)
{
	const char *answer;

	/* The read, the signals that end sudo ending it alone. */
	answer = authenticate_ask(prompt, secret, size, flags);
	if (answer == NULL) {
		record->refused = "no password given";
		record_write(record);
		record->refused = NULL;
		return PASSKEY_ASK_GIVEN_UP;
	}

	/* Nothing typed. */
	if (secret[0] == '\0')
		return PASSKEY_ASK_EMPTY;

	/* Succeeded: a secret. */
	return PASSKEY_ASK_TYPED;
}

/*
 * Runs passkey with request (wiped as soon as it is written) and reads its
 * answer, for at most milliseconds.  With a terminal (not -1) the key is
 * waited for: a touch asked for is said there, and Enter gives the key up,
 * for the password when the account has one (password).
 * Returns PASSKEY_RUN_*; the answer and passkey's status are in *answer.
 */
static int
passkey_run(
	char *request,
	size_t length,
	int milliseconds,
	int terminal,
	int password,
	struct passkey_answer *answer)
{
	static const char touch_text[] =
		"sudo: touch the security key, or lift it for a second and hold it to the NFC reader\n";
	static const char enter_password_text[] =
		"sudo: press Enter for the password (a USB key plugged in now is seen only by the next sudo)\n";
	static const char enter_give_up_text[] =
		"sudo: press Enter to give up (a USB key plugged in now is seen only by the next sudo)\n";
	const char *enter_text;
	struct sigaction saved[PASSKEY_SIGNALS];
	struct sigaction stop;
	struct sigaction broken;
	struct termios original;
	struct pollfd waits[2];
	sigset_t held;
	sigset_t previous;
	char typed[64];
	char *enter;
	uint64_t deadline;
	uint64_t now;
	uint64_t remaining;
	size_t done;
	ssize_t amount;
	pid_t child;
	int input[2];
	int output[2];
	int outcome;
	int ended;
	int touch;
	int watching;
	int noted;
	int ready;
	int count;
	int status;
	int wait;
	int error;
	short gone;
	size_t index;

	/* What Enter does while the key is waited for. */
	enter_text = enter_password_text;
	if (!password)
		enter_text = enter_give_up_text;

	/* Nothing read yet. */
	answer->length = 0U;
	answer->result = PASSKEY_ANSWER_BAD;
	answer->status = -1;

	/* The request's pipe and the answer's. */
	error = pipe2(input, O_CLOEXEC);
	if (error != 0) {
		explicit_bzero(request, length);
		return PASSKEY_RUN_NONE;
	}

	/* The answer's pipe. */
	error = pipe2(output, O_CLOEXEC);
	if (error != 0) {
		explicit_bzero(request, length);
		(void)close(input[0]);
		(void)close(input[1]);
		return PASSKEY_RUN_NONE;
	}

	/* The signals that end sudo are noted from here, and held over the fork. */
	passkey_signals_hold(saved, &stop, &broken);
	(void)sigemptyset(&held);
	for (index = 0U; index < PASSKEY_SIGNALS; index++)
		(void)sigaddset(&held, passkey_signals[index]);

	/* Held until the child has its pipes. */
	(void)sigprocmask(SIG_BLOCK, &held, &previous);
	child = fork();
	if (child == 0)
		passkey_child(input[0], output[1]);

	/* The parent takes its own mask back. */
	(void)sigprocmask(SIG_SETMASK, &previous, NULL);
	(void)close(input[0]);
	(void)close(output[1]);
	if (child < 0) {
		explicit_bzero(request, length);
		(void)close(input[1]);
		(void)close(output[0]);
		passkey_signals_release(saved, &stop, &broken);
		if (passkey_signal == 0)
			return PASSKEY_RUN_NONE;

		/* A signal that came meanwhile ends sudo. */
		(void)raise((int)passkey_signal);
		return PASSKEY_RUN_SIGNAL;
	}

	/* The whole request, then nothing more; a passkey that is gone is found by its answer. */
	done = 0U;
	while (done < length) {
		amount = write(input[1], request + done, length - done);
		if (amount < 0 && errno == EINTR)
			continue;

		/* The pipe takes no more. */
		if (amount <= 0)
			break;

		/* The bytes passkey has taken. */
		done += (size_t)amount;
	}

	/* Nothing of the request stays. */
	explicit_bzero(request, length);
	(void)close(input[1]);

	/* The answer, until its end, the deadline, Enter or a signal. */
	deadline = passkey_now_ms() + (uint64_t)milliseconds;
	outcome = PASSKEY_RUN_ANSWERED;
	ended = 0;
	watching = 0;
	noted = 0;
	for (;;) {
		if (passkey_signal != 0) {
			outcome = PASSKEY_RUN_SIGNAL;
			break;
		}

		/* The time left. */
		now = passkey_now_ms();
		if (now >= deadline) {
			outcome = PASSKEY_RUN_NONE;
			break;
		}

		/* The time left before the deadline. */
		remaining = deadline - now;
		wait = PASSKEY_SLICE_MS;
		if (remaining < (uint64_t)wait)
			wait = (int)remaining;

		/* passkey, and the terminal while Enter is watched for. */
		waits[0].fd = output[0];
		waits[0].events = POLLIN;
		waits[0].revents = 0;
		waits[1].fd = -1;
		if (watching)
			waits[1].fd = terminal;

		/* A terminal watched gives its input. */
		waits[1].events = POLLIN;
		waits[1].revents = 0;
		ready = poll(waits, 2U, wait);
		if (ready <= 0)
			continue;

		/* What passkey wrote. */
		if (waits[0].revents != 0) {
			amount = read(output[0], answer->text + answer->length, sizeof(answer->text) - answer->length);
			if (amount < 0 && errno == EINTR)
				continue;

			/* The end of the answer, or a failed read. */
			if (amount <= 0)
				ended = 1;
			else
				answer->length += (size_t)amount;

			/* What the whole of it says so far. */
			answer->result = passkey_reply_read(answer->text, answer->length, ended, &touch, answer->line, sizeof(answer->line));

			/* The first time the key waits: said at the terminal, and Enter watched for. */
			if (touch && terminal >= 0 && !noted) {
				noted = 1;
				watching = passkey_watch(terminal, &original);
				(void)write(terminal, touch_text, sizeof(touch_text) - 1U);
				(void)write(terminal, enter_text, strlen(enter_text));
			}

			/* The answer is whole, or never will be one. */
			if (answer->result != PASSKEY_ANSWER_MORE)
				break;
		}

		/* A line typed at the terminal; a terminal that is gone is watched no more. */
		if (watching && waits[1].revents != 0) {
			amount = read(terminal, typed, sizeof(typed));
			if (amount < 0 && errno == EINTR)
				continue;

			/* An end of file typed (Ctrl-D) is read once and leaves the terminal there. */
			gone = waits[1].revents & (POLLHUP | POLLERR | POLLNVAL);
			if (amount == 0 && gone == 0)
				continue;

			/* A terminal that is gone is not watched again. */
			if (amount <= 0) {
				(void)tcsetattr(terminal, TCSAFLUSH, &original);
				watching = 0;
				continue;
			}

			/* A line ends with Enter or a carriage return. */
			enter = memchr(typed, '\n', (size_t)amount);
			if (enter == NULL)
				enter = memchr(typed, '\r', (size_t)amount);

			/* Nothing typed stays. */
			explicit_bzero(typed, sizeof(typed));
			if (enter != NULL) {
				outcome = PASSKEY_RUN_ENTER;
				break;
			}
		}
	}

	/* passkey ends: on its own after its whole answer, at once otherwise. */
	count = 0;
	if (outcome != PASSKEY_RUN_ANSWERED || !ended)
		count = 1;

	/* passkey's end, forced when it has not answered. */
	status = passkey_end(child, count, deadline);
	answer->status = status;

	/* The terminal and the signals as before. */
	if (watching)
		(void)tcsetattr(terminal, TCSAFLUSH, &original);

	/* The answer's pipe is done. */
	(void)close(output[0]);
	passkey_signals_release(saved, &stop, &broken);

	/*
	 * A signal noted at any time up to here ends sudo now, as it would
	 * have; one that comes later finds its own action again.
	 */
	if (passkey_signal != 0) {
		outcome = PASSKEY_RUN_SIGNAL;
		(void)raise((int)passkey_signal);
	}

	/* Succeeded in running it: how it ended. */
	return outcome;
}

/*
 * The child that becomes passkey: a session of its own, root in every ID, "/",
 * the pipes on 0 and 1, /dev/null on 2, nothing else open, default signals,
 * and no environment.  It does not return.
 */
static void
passkey_child(
	int input,
	int output)
{
	static char program[] = "passkey";
	static char *arguments[] = { program, NULL };
	static char *environment[] = { NULL };
	struct sigaction action;
	sigset_t none;
	pid_t session;
	int descriptor;
	int number;
	int error;

	/* Its own session and process group, so that sudo can end all of it. */
	session = setsid();
	if (session < 0)
		_exit(127);

	/* Root alone: no group of the caller's. */
	error = setgroups(0, NULL);
	if (error != 0)
		_exit(127);

	/* Root's group. */
	error = setgid(0);
	if (error != 0)
		_exit(127);

	/* Root's user. */
	error = setuid(0);
	if (error != 0)
		_exit(127);

	/* The root directory. */
	error = chdir("/");
	if (error != 0)
		_exit(127);

	/* The pipes on 0 and 1. */
	error = dup2(input, 0);
	if (error < 0)
		_exit(127);

	/* The answer goes to the pipe. */
	error = dup2(output, 1);
	if (error < 0)
		_exit(127);

	/* /dev/null on 2, and nothing else open. */
	descriptor = open("/dev/null", O_RDWR);
	if (descriptor < 0)
		_exit(127);

	/* Nothing is said on standard error. */
	error = dup2(descriptor, 2);
	if (error < 0)
		_exit(127);

	/* Nothing else of sudo's stays open. */
	error = closefrom(3);
	if (error != 0)
		_exit(127);

	/* Every signal at its default, none held. */
	memset(&action, 0, sizeof(action));
	(void)sigemptyset(&action.sa_mask);
	action.sa_handler = SIG_DFL;
	for (number = 1; number < NSIG; number++)
		(void)sigaction(number, &action, NULL);

	/* No signal held. */
	(void)sigemptyset(&none);
	(void)sigprocmask(SIG_SETMASK, &none, NULL);
	(void)umask(077);

	/* passkey, with an empty environment; nothing if it cannot be run. */
	(void)execve(SUDO_PASSKEY_PROGRAM, arguments, environment);
	_exit(127);
}

/*
 * Waits for passkey to be gone: until deadline when it is ending on its own,
 * else with SIGTERM to its group, SIGKILL after SUDO_PASSKEY_END_MS.  Returns
 * its exit status, or -1 when it did not end with one or had to be ended:
 * out of time or given up, it has not succeeded, however it then exits.
 */
static int
passkey_end(
	pid_t child,
	int end_now,
	uint64_t deadline)
{
	uint64_t limit;
	uint64_t now;
	pid_t reaped;
	int status;
	int killed;
	int ended;

	/* Ending on its own: until the deadline, or a signal that ends sudo. */
	status = 0;
	reaped = 0;
	if (!end_now) {
		for (;;) {
			reaped = waitpid(child, &status, WNOHANG);
			if (reaped < 0 && errno == EINTR)
				reaped = 0;

			/* Reaped, or the wait failed. */
			if (reaped != 0)
				break;

			/* The time now, against the deadline. */
			now = passkey_now_ms();
			if (now >= deadline || passkey_signal != 0)
				break;

			/* A short rest before the next look. */
			(void)poll(NULL, 0, PASSKEY_REAP_MS);
		}
	}

	/* Ended: SIGTERM, then SIGKILL when it does not go. */
	if (reaped == 0) {
		passkey_kill(child, SIGTERM);
		limit = passkey_now_ms() + (uint64_t)SUDO_PASSKEY_END_MS;
		killed = 0;
		for (;;) {
			reaped = waitpid(child, &status, WNOHANG);
			if (reaped < 0 && errno == EINTR)
				reaped = 0;

			/* Reaped, or the wait failed. */
			if (reaped != 0)
				break;

			/* Past the limit it is killed. */
			now = passkey_now_ms();
			if (!killed && now >= limit) {
				passkey_kill(child, SIGKILL);
				killed = 1;
			}

			/* A short rest before the next look. */
			(void)poll(NULL, 0, PASSKEY_REAP_MS);
		}

		/* Ended by sudo. */
		return -1;
	}

	/* A status only when it was reaped and ended by exit. */
	if (reaped != child)
		return -1;

	/* One that exited has a status. */
	ended = WIFEXITED(status);
	if (!ended)
		return -1;

	/* Succeeded: its exit status. */
	return WEXITSTATUS(status);
}

/* Signals passkey's process group, or passkey alone before it made one. */
static void
passkey_kill(
	pid_t child,
	int number)
{
	int error;

	/* The group, with passkey's helpers in it. */
	error = kill(-child, number);
	if (error != 0)
		(void)kill(child, number);
}

/*
 * Turns echo off and drops what was typed, so that a line typed from now on is
 * seen.  Returns 1 with the settings to put back, or 0.
 */
static int
passkey_watch(
	int terminal,
	struct termios *saved)
{
	struct termios quiet;
	int error;

	/* The settings as they are. */
	error = tcgetattr(terminal, saved);
	if (error != 0)
		return 0;

	/* No echo; TCSAFLUSH drops the input waiting. */
	quiet = *saved;
	quiet.c_lflag &= ~(tcflag_t)(ECHO | ECHONL);
	error = tcsetattr(terminal, TCSAFLUSH, &quiet);
	if (error != 0)
		return 0;

	/* Succeeded: watched. */
	return 1;
}

/* Notes a signal that ends sudo (async-signal-safe). */
static void
passkey_signal_note(
	int number)
{
	/* Only noted: the loop ends passkey first. */
	passkey_signal = number;
}

/* Notes the signals that end sudo and holds off SIGTSTP and SIGPIPE while passkey runs. */
static void
passkey_signals_hold(
	struct sigaction *saved,
	struct sigaction *stop,
	struct sigaction *broken)
{
	struct sigaction action;
	size_t index;

	/* No restart, so that a wait ends at once. */
	passkey_signal = 0;
	memset(&action, 0, sizeof(action));
	(void)sigemptyset(&action.sa_mask);
	action.sa_handler = passkey_signal_note;
	for (index = 0U; index < PASSKEY_SIGNALS; index++)
		(void)sigaction(passkey_signals[index], &action, &saved[index]);

	/* A stop would leave the key asked for by a program nobody can see. */
	action.sa_handler = SIG_IGN;
	(void)sigaction(SIGTSTP, &action, stop);

	/* A passkey that ended before reading must not end sudo with it. */
	(void)sigaction(SIGPIPE, &action, broken);
}

/* Puts the signals back as they were. */
static void
passkey_signals_release(
	const struct sigaction *saved,
	const struct sigaction *stop,
	const struct sigaction *broken)
{
	size_t index;

	/* Each as before. */
	for (index = 0U; index < PASSKEY_SIGNALS; index++)
		(void)sigaction(passkey_signals[index], &saved[index], NULL);

	/* The two held off, as before. */
	(void)sigaction(SIGTSTP, stop, NULL);
	(void)sigaction(SIGPIPE, broken, NULL);
}

/* The monotonic clock in milliseconds. */
static uint64_t
passkey_now_ms(void)
{
	struct timespec now;

	/* The clock no date setting moves. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}
