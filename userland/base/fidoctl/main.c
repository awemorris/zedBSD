/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * fidoctl: a security key's information, PIN, credentials and assertions
 * (ws161-p004; plan/ws161/phase001 section 9.4), over libpasskey.
 *
 *   fidoctl list
 *   fidoctl [-d NODE] info
 *   fidoctl [-d NODE] set-pin              the new PIN on standard input
 *   fidoctl [-d NODE] change-pin           the current PIN, then the new one
 *   fidoctl [-d NODE] [-p] register RP USER
 *   fidoctl [-d NODE] [-p] [-s] assert RP CREDENTIAL
 *   fidoctl [-d NODE] list-credentials      the PIN
 *   fidoctl [-d NODE] [-y] delete-credential ID    the PIN
 *   fidoctl [-s] verify RP CREDENTIAL KEY CLIENT-DATA-HASH AUTH-DATA SIGNATURE
 *
 * Without -d the first key listed is used, taken for this program alone
 * while it runs (zedBSD's grab); with no USB key, the first key held to an
 * NFC reader (ws161-p005: a smart card slot /dev/smartcardN with a card,
 * listed as "card" lines; -d names one too).  -s asks an assertion without the
 * user's presence (up false: no touch, ws199-p001, to see what a key answers),
 * and verify -s takes one without the user present.  -p reads the PIN from
 * standard input and
 * asks the key to verify the user.  A PIN never comes from the command line.
 *
 * register prints the new credential's ID, its COSE public key and its
 * signature count; assert asks for an assertion over a new random client
 * data hash and prints it; verify checks such an assertion with the public
 * key alone (no key is needed).  Bytes are written and read as hexadecimal.
 * list-credentials and delete-credential read the PIN as the other commands
 * that need one do, and work on the credentials the key keeps of its own
 * (CTAP 2.1 credential management).  delete-credential (also --yes for -y)
 * shows what it would delete and asks for "yes" unless -y is given; standard
 * input that is not a terminal needs -y.  --device NODE is -d NODE.
 *
 * Each answer is a line "NAME VALUE"; an error is a line on standard error
 * and the exit status 1.
 */

#include "userland/base/libpasskey/crypto.h"
#include "userland/base/libpasskey/ctap2.h"
#include "userland/base/libpasskey/ctap2-manage.h"
#include "userland/base/libpasskey/hid.h"
#include "userland/base/libpasskey/nfc.h"
#include "userland/base/libpasskey/os.h"
#include "userland/base/libpasskey/verify.h"

#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

/* How long a command may wait (a touch included), and how long the channel's opening may take. */
#define FIDOCTL_COMMAND_MS	30000U
#define FIDOCTL_OPEN_MS		3000U

/* The longest PIN line read, the user ID's size, and the longest hexadecimal argument taken. */
#define FIDOCTL_PIN_LINE	72U
#define FIDOCTL_USER_ID_SIZE	16U
#define FIDOCTL_BYTES_MAX	1024U

/* The start of a smart card slot's node (a key held to an NFC reader). */
#define FIDOCTL_CARD_PREFIX	"/dev/smartcard"

/* An open key: its node (a raw HID one, or a smart card slot), its channel or applet and transport, the device, what it is, and the PIN protocol chosen. */
struct fidoctl_key {
	struct pk_os_hid handle;
	struct pk_os_card card;
	struct pk_hid hid;
	struct pk_nfc nfc;
	struct pk_transport transport;
	struct pk_device device;
	struct pk_info info;
	unsigned protocol;
};

/* The commands. */
enum fidoctl_kind {
	FIDOCTL_LIST,
	FIDOCTL_INFO,
	FIDOCTL_SET_PIN,
	FIDOCTL_CHANGE_PIN,
	FIDOCTL_REGISTER,
	FIDOCTL_ASSERT,
	FIDOCTL_VERIFY,
	FIDOCTL_LIST_CREDENTIALS,
	FIDOCTL_DELETE_CREDENTIAL
};

/* A command: its name, the number of its arguments, and which it is. */
struct fidoctl_command {
	const char *name;
	int arguments;
	enum fidoctl_kind kind;
};

/* The commands the program knows (read only). */
static const struct fidoctl_command fidoctl_commands[] = {
	{ "list", 0, FIDOCTL_LIST },
	{ "info", 0, FIDOCTL_INFO },
	{ "set-pin", 0, FIDOCTL_SET_PIN },
	{ "change-pin", 0, FIDOCTL_CHANGE_PIN },
	{ "register", 2, FIDOCTL_REGISTER },
	{ "assert", 2, FIDOCTL_ASSERT },
	{ "verify", 6, FIDOCTL_VERIFY },
	{ "list-credentials", 0, FIDOCTL_LIST_CREDENTIALS },
	{ "delete-credential", 1, FIDOCTL_DELETE_CREDENTIAL }
};

/* The long names of the options that have one (read only, ended by an all-zero entry). */
static const struct option fidoctl_long_options[] = {
	{ "device", required_argument, NULL, 'd' },
	{ "yes", no_argument, NULL, 'y' },
	{ NULL, 0, NULL, 0 }
};

/* A range of code points. */
struct fidoctl_range {
	uint32_t first;
	uint32_t last;
};

/*
 * The characters of a key's texts that are not shown, in their order (read
 * only): the C0 and C1 controls (and DEL), the soft hyphen, the combining
 * grapheme joiner, the Arabic letter mark, the Hangul fillers, the Khmer
 * inherent vowels, the Mongolian variation selectors, the zero width
 * characters and directional marks, the line and paragraph separators and
 * directional embeddings and overrides, the invisible operators and isolates,
 * the blank Braille pattern, the Hangul filler, the variation selectors, the
 * byte order mark, the halfwidth Hangul filler, the unassigned specials and
 * the interlinear annotation marks, the shorthand and musical format
 * controls, and the plane of tags and further variation selectors.
 */
static const struct fidoctl_range fidoctl_hidden[] = {
	{ 0x0000U, 0x001fU },
	{ 0x007fU, 0x009fU },
	{ 0x00adU, 0x00adU },
	{ 0x034fU, 0x034fU },
	{ 0x061cU, 0x061cU },
	{ 0x115fU, 0x1160U },
	{ 0x17b4U, 0x17b5U },
	{ 0x180bU, 0x180fU },
	{ 0x200bU, 0x200fU },
	{ 0x2028U, 0x202eU },
	{ 0x2060U, 0x206fU },
	{ 0x2800U, 0x2800U },
	{ 0x3164U, 0x3164U },
	{ 0xfe00U, 0xfe0fU },
	{ 0xfeffU, 0xfeffU },
	{ 0xffa0U, 0xffa0U },
	{ 0xfff0U, 0xfffbU },
	{ 0x1bca0U, 0x1bca3U },
	{ 0x1d173U, 0x1d17aU },
	{ 0xe0000U, 0xe0fffU }
};

/* The signals that end the program, which must not leave the terminal without echo (read only). */
static const int fidoctl_endings[] = { SIGHUP, SIGINT, SIGQUIT, SIGTERM };

/* The terminal as it was before a PIN is read; written before the handler that reads it is installed. */
static struct termios fidoctl_terminal;

/* Whether the touch has been asked for in this command (the keepalive's request is printed once). */
static int fidoctl_touch_asked;

static int fidoctl_list(void);
static int fidoctl_open(const char *path, struct fidoctl_key *key);
static int fidoctl_open_card(const char *path, struct fidoctl_key *key);
static int fidoctl_card_answers(const char *path);
static int fidoctl_ready(struct fidoctl_key *key);
static void fidoctl_close(struct fidoctl_key *key);
static int fidoctl_info(struct fidoctl_key *key);
static int fidoctl_set_pin(struct fidoctl_key *key);
static int fidoctl_change_pin(struct fidoctl_key *key);
static int fidoctl_register(struct fidoctl_key *key, int use_pin, const char *rp_id, const char *user);
static int fidoctl_assert(struct fidoctl_key *key, int use_pin, int silent, const char *rp_id, const char *credential);
static int fidoctl_verify(int silent, char **arguments);
static int fidoctl_list_credentials(struct fidoctl_key *key);
static int fidoctl_print_party_credentials(struct fidoctl_key *key, const struct pk_manage_token *token, const struct pk_manage_party *party);
static int fidoctl_delete_credential(struct fidoctl_key *key, const uint8_t *id, size_t id_size, int yes);
static int fidoctl_manage_ready(const struct fidoctl_key *key);
static int fidoctl_read_parties(struct fidoctl_key *key, const struct pk_manage_token *token, struct pk_manage_party **parties, uint32_t *count);
static int fidoctl_find_credential(struct fidoctl_key *key, const struct pk_manage_token *token, const uint8_t *id, size_t id_size, struct pk_manage_party *party, struct pk_manage_credential *credential);
static void fidoctl_print_party(FILE *stream, const struct pk_manage_party *party);
static void fidoctl_print_credential(FILE *stream, const struct pk_manage_credential *credential);
static void fidoctl_print_name(FILE *stream, const char *name, const char *text);
static void fidoctl_clean_text(char *clean, size_t size, const char *text);
static int fidoctl_ask_delete(const struct pk_manage_party *party, const struct pk_manage_credential *credential);
static void fidoctl_hex_write(FILE *stream, const char *name, const uint8_t *bytes, size_t size);
static int fidoctl_manage_fail(const char *step, int error, const struct fidoctl_key *key);
static int fidoctl_token(struct fidoctl_key *key, unsigned permissions, const char *rp_id, uint8_t *token, size_t *token_size);
static int fidoctl_read_pin(const char *prompt, char *pin, size_t size);
static void fidoctl_restore_terminal(int number);
static int fidoctl_pin_valid(const char *pin);
static int fidoctl_hex_read(const char *text, uint8_t *bytes, size_t capacity, size_t *size);
static int fidoctl_hex_digit(char digit, unsigned *value);
static void fidoctl_hex_print(const char *name, const uint8_t *bytes, size_t size);
static void fidoctl_keepalive(void *context, uint8_t status);
static int fidoctl_fail(const char *step, int error, const struct fidoctl_key *key);
static int fidoctl_usage(void);

/*
 * Carries out one command; the exit status says whether it succeeded.
 */
int
main(
	int argc,
	char **argv)
{
	struct fidoctl_key key;
	const struct fidoctl_command *chosen;
	const char *path;
	uint8_t id[PK_CREDENTIAL_ID_MAX];
	size_t id_size;
	size_t index;
	int use_pin;
	int silent;
	int yes;
	int terminal;
	int option;
	int status;
	int error;
	int compared;

	/* Standard input read a character at a time, so that no PIN stays in a buffer of the stream. */
	(void)setvbuf(stdin, NULL, _IONBF, 0);

	/* The options: the node, whether a PIN is read, whether an assertion asks no touch, and whether a deletion asks. */
	path = NULL;
	use_pin = 0;
	silent = 0;
	yes = 0;
	for (;;) {
		option = getopt_long(argc, argv, "d:psy", fidoctl_long_options, NULL);
		if (option == -1)
			break;
		if (option == 'd')
			path = optarg;
		else if (option == 'p')
			use_pin = 1;
		else if (option == 's')
			silent = 1;
		else if (option == 'y')
			yes = 1;
		else
			return fidoctl_usage();
	}

	/* A command is needed. */
	if (optind >= argc)
		return fidoctl_usage();

	/* The command, by its name and its arguments' number. */
	chosen = NULL;
	for (index = 0U; index < sizeof(fidoctl_commands) / sizeof(fidoctl_commands[0]); index++) {
		compared = strcmp(argv[optind], fidoctl_commands[index].name);
		if (compared == 0 && argc - optind - 1 == fidoctl_commands[index].arguments) {
			chosen = &fidoctl_commands[index];
			break;
		}
	}

	/* None known. */
	if (chosen == NULL)
		return fidoctl_usage();

	/* The commands that need no key. */
	if (chosen->kind == FIDOCTL_LIST) {
		status = fidoctl_list();
		return status;
	}

	/* verify needs only its arguments. */
	if (chosen->kind == FIDOCTL_VERIFY) {
		status = fidoctl_verify(silent, argv + optind + 1);
		return status;
	}

	/* delete-credential: the ID read, and someone to ask, before a key is opened. */
	id_size = 0U;
	if (chosen->kind == FIDOCTL_DELETE_CREDENTIAL) {
		error = fidoctl_hex_read(argv[optind + 1], id, sizeof(id), &id_size);
		if (error == 0 && id_size == 0U)
			error = EINVAL;
		if (error != 0)
			return fidoctl_fail("the arguments", error, NULL);
		terminal = isatty(STDIN_FILENO);
		if (!terminal && !yes) {
			fprintf(stderr, "fidoctl: delete-credential asks before it deletes; use -y when standard input is not a terminal\n");
			return 2;
		}
	}

	/* The key. */
	error = fidoctl_open(path, &key);
	if (error != 0)
		return 1;

	/* The command on it. */
	switch (chosen->kind) {
	case FIDOCTL_INFO:
		status = fidoctl_info(&key);
		break;
	case FIDOCTL_SET_PIN:
		status = fidoctl_set_pin(&key);
		break;
	case FIDOCTL_CHANGE_PIN:
		status = fidoctl_change_pin(&key);
		break;
	case FIDOCTL_REGISTER:
		status = fidoctl_register(&key, use_pin, argv[optind + 1], argv[optind + 2]);
		break;
	case FIDOCTL_LIST_CREDENTIALS:
		status = fidoctl_list_credentials(&key);
		break;
	case FIDOCTL_DELETE_CREDENTIAL:
		status = fidoctl_delete_credential(&key, id, id_size, yes);
		break;
	default:
		status = fidoctl_assert(&key, use_pin, silent, argv[optind + 1], argv[optind + 2]);
		break;
	}

	/* Done: the key given back. */
	fidoctl_close(&key);
	return status;
}

/* Prints each security key: its node, vendor and product, and name. */
static int
fidoctl_list(void)
{
	struct pk_os_device devices[PK_OS_DEVICES_MAX];
	size_t count;
	size_t answered;
	size_t index;
	int error;

	/* The keys. */
	error = pk_os_list(devices, PK_OS_DEVICES_MAX, &count);
	if (error != 0)
		return fidoctl_fail("list", error, NULL);

	/* One line each. */
	for (index = 0U; index < count; index++)
		printf("device %s %04x:%04x %s\n", devices[index].path, devices[index].vendor, devices[index].product, devices[index].name);
	printf("devices %lu\n", (unsigned long)count);

	/*
	 * The smart card slots that say they hold a card: a "card" line for
	 * each whose card answers the FIDO applet (a key held to an NFC
	 * reader), a "slot" line with why for the others, which are not
	 * counted (BUG-286: a reader's SAM slot says present but answers
	 * nothing).
	 */
	error = pk_os_list_cards(devices, PK_OS_DEVICES_MAX, &count);
	if (error != 0)
		count = 0U;
	answered = 0U;
	for (index = 0U; index < count; index++) {
		error = fidoctl_card_answers(devices[index].path);
		if (error != 0) {
			printf("slot %s %04x:%04x %s: %s\n", devices[index].path, devices[index].vendor, devices[index].product, devices[index].name, strerror(error));
			continue;
		}

		/* A key: counted. */
		printf("card %s %04x:%04x %s\n", devices[index].path, devices[index].vendor, devices[index].product, devices[index].name);
		answered++;
	}

	/* The keys counted. */
	printf("cards %lu\n", (unsigned long)answered);

	/* Succeeded. */
	return 0;
}

/*
 * Opens a key (the first listed when path is NULL), takes its channel and
 * asks what it is.  Returns 0, or an errno value after printing why.
 */
static int
fidoctl_open(
	const char *path,
	struct fidoctl_key *key)
{
	struct pk_os_device devices[PK_OS_DEVICES_MAX];
	struct pk_hid_io io;
	size_t count;
	size_t first;
	int error;
	int same;

	/* The first key, when none is named: a USB one, else one held to an NFC reader. */
	memset(key, 0, sizeof(*key));
	key->handle.descriptor = -1;
	key->card.descriptor = -1;
	if (path == NULL) {
		error = pk_os_list(devices, PK_OS_DEVICES_MAX, &count);
		if (error != 0) {
			(void)fidoctl_fail("list", error, NULL);
			return error;
		}

		/* No USB key: the first card held to an NFC reader that answers the FIDO applet. */
		first = 0U;
		if (count == 0U) {
			error = pk_os_list_cards(devices, PK_OS_DEVICES_MAX, &count);
			if (error != 0)
				count = 0U;
			for (first = 0U; first < count; first++) {
				error = fidoctl_card_answers(devices[first].path);
				if (error == 0)
					break;
			}
		}

		/* At least one key, the first taken. */
		if (first == count) {
			(void)fidoctl_fail("no security key", ENODEV, NULL);
			return ENODEV;
		}

		/* Its node. */
		path = devices[first].path;
	}

	/* A smart card slot: the NFC transport. */
	same = strncmp(path, FIDOCTL_CARD_PREFIX, sizeof(FIDOCTL_CARD_PREFIX) - 1U);
	if (same == 0) {
		error = fidoctl_open_card(path, key);
		if (error != 0)
			return error;
		return fidoctl_ready(key);
	}

	/* The node, taken for this program alone. */
	error = pk_os_open(&key->handle, path, 1, &io);
	if (error != 0) {
		(void)fidoctl_fail(path, error, NULL);
		return error;
	}

	/* The channel, and CTAP2 over it. */
	error = pk_hid_open(&key->hid, &io, FIDOCTL_OPEN_MS);
	if (error != 0) {
		(void)fidoctl_fail("CTAPHID INIT", error, NULL);
		pk_os_close(&key->handle);
		return error;
	}

	/* CTAP2 over the channel. */
	(void)pk_hid_transport(&key->transport, &key->hid);

	/* Succeeded when the key says what it is. */
	error = fidoctl_ready(key);
	return error;
}

/*
 * Opens a key held to an NFC reader: the slot's card powered and the FIDO
 * applet selected, CTAP2 over it.  Returns 0, or an errno value after
 * printing why.
 */
static int
fidoctl_open_card(
	const char *path,
	struct fidoctl_key *key)
{
	struct pk_nfc_io io;
	int error;

	/* The slot, its card powered and claimed for this program. */
	error = pk_os_card_open(&key->card, path, &io);
	if (error != 0) {
		(void)fidoctl_fail(path, error, NULL);
		return error;
	}

	/* The FIDO applet. */
	error = pk_nfc_open(&key->nfc, &io, FIDOCTL_OPEN_MS);
	if (error != 0) {
		(void)fidoctl_fail("NFC SELECT", error, NULL);
		pk_os_card_close(&key->card);
		return error;
	}

	/* Succeeded: CTAP2 over the applet. */
	(void)pk_nfc_transport(&key->transport, &key->nfc);
	return 0;
}

/*
 * Whether a smart card slot's card answers the FIDO applet: the card
 * powered, the applet selected, and the slot given back, nothing printed.
 * Returns 0, or an errno value (EBUSY while another program holds the
 * slot, EIO from a slot whose card does not answer).
 */
static int
fidoctl_card_answers(
	const char *path)
{
	struct pk_os_card card;
	struct pk_nfc_io io;
	struct pk_nfc nfc;
	int error;

	/* The slot, its card powered. */
	card.descriptor = -1;
	error = pk_os_card_open(&card, path, &io);
	if (error != 0)
		return error;

	/* The FIDO applet; the card powered off again either way. */
	error = pk_nfc_open(&nfc, &io, FIDOCTL_OPEN_MS);
	pk_os_card_close(&card);
	return error;
}

/*
 * Starts CTAP2 on an open key's transport (a touch's wait told), asks what
 * the key is and chooses its PIN protocol.  Returns 0, or an errno value
 * after printing why (the key closed).
 */
static int
fidoctl_ready(
	struct fidoctl_key *key)
{
	int error;

	/* The device, a touch's wait told. */
	pk_device_init(&key->device, &key->transport, FIDOCTL_COMMAND_MS);
	key->device.keepalive = fidoctl_keepalive;

	/* What the key is. */
	error = pk_ctap2_get_info(&key->device, &key->info);
	if (error != 0) {
		(void)fidoctl_fail("GetInfo", error, key);
		fidoctl_close(key);
		return error;
	}

	/* The newer PIN protocol it has. */
	key->protocol = pk_ctap2_choose_protocol(&key->info);

	/* Succeeded: the key is open. */
	return 0;
}

/* Gives the key back. */
static void
fidoctl_close(
	struct fidoctl_key *key)
{
	/* The node (and the grab), or the slot (its card powered off). */
	pk_os_close(&key->handle);
	pk_os_card_close(&key->card);
}

/* Prints what the key is, and its PIN's retries when it has a PIN. */
static int
fidoctl_info(
	struct fidoctl_key *key)
{
	const char *pin;
	const char *resident;
	unsigned retries;
	int error;

	/* The versions GetInfo gave. */
	printf("versions");
	if ((key->info.versions & PK_INFO_FIDO_2_0) != 0U)
		printf(" FIDO_2_0");
	if ((key->info.versions & PK_INFO_FIDO_2_1) != 0U)
		printf(" FIDO_2_1");
	if ((key->info.versions & PK_INFO_U2F_V2) != 0U)
		printf(" U2F_V2");
	printf("\n");

	/* Whether it has a PIN: set, not yet set, or no PIN function. */
	pin = "none";
	if ((key->info.options & PK_OPTION_CLIENT_PIN) != 0U)
		pin = "unset";
	if ((key->info.options & PK_OPTION_CLIENT_PIN_SET) != 0U)
		pin = "set";

	/* Whether it keeps credentials of its own. */
	resident = "no";
	if ((key->info.options & PK_OPTION_RK) != 0U)
		resident = "yes";

	/* The identity, the PIN, the protocol and the limits. */
	fidoctl_hex_print("aaguid", key->info.aaguid, sizeof(key->info.aaguid));
	printf("client-pin %s\n", pin);
	printf("pin-protocol %u\n", key->protocol);
	printf("resident-keys %s\n", resident);
	printf("min-pin-length %lu\n", (unsigned long)key->info.min_pin_length);
	printf("max-message %lu\n", (unsigned long)key->info.max_message);

	/* The PIN's retries, when a PIN is set. */
	if ((key->info.options & PK_OPTION_CLIENT_PIN_SET) != 0U && key->protocol != 0U) {
		error = pk_ctap2_pin_retries(&key->device, key->protocol, &retries);
		if (error != 0)
			return fidoctl_fail("getPINRetries", error, key);
		printf("pin-retries %u\n", retries);
	}

	/* Succeeded. */
	return 0;
}

/* Sets the key's first PIN, read from standard input. */
static int
fidoctl_set_pin(
	struct fidoctl_key *key)
{
	char pin[FIDOCTL_PIN_LINE];
	int error;

	/* The new PIN. */
	error = fidoctl_read_pin("New PIN: ", pin, sizeof(pin));
	if (error != 0)
		return fidoctl_fail("the PIN", error, NULL);

	/* Set, and the PIN forgotten. */
	error = pk_ctap2_set_pin(&key->device, key->protocol, pin);
	pk_crypto_wipe(pin, sizeof(pin));
	if (error != 0)
		return fidoctl_fail("setPIN", error, key);

	/* Succeeded. */
	printf("pin set\n");
	return 0;
}

/* Changes the key's PIN: the current one, then the new one, from standard input. */
static int
fidoctl_change_pin(
	struct fidoctl_key *key)
{
	char current[FIDOCTL_PIN_LINE];
	char pin[FIDOCTL_PIN_LINE];
	int error;

	/* The current PIN and the new one. */
	error = fidoctl_read_pin("Current PIN: ", current, sizeof(current));
	if (error == 0)
		error = fidoctl_read_pin("New PIN: ", pin, sizeof(pin));
	if (error != 0) {
		pk_crypto_wipe(current, sizeof(current));
		return fidoctl_fail("the PINs", error, NULL);
	}

	/* Changed, and both forgotten. */
	error = pk_ctap2_change_pin(&key->device, key->protocol, current, pin);
	pk_crypto_wipe(current, sizeof(current));
	pk_crypto_wipe(pin, sizeof(pin));
	if (error != 0)
		return fidoctl_fail("changePIN", error, key);

	/* Succeeded. */
	printf("pin changed\n");
	return 0;
}

/* Makes a credential for a relying party and a user, and prints it. */
static int
fidoctl_register(
	struct fidoctl_key *key,
	int use_pin,
	const char *rp_id,
	const char *user)
{
	struct pk_make_request request;
	struct pk_made_credential credential;
	uint8_t user_id[FIDOCTL_USER_ID_SIZE];
	uint8_t token[PK_PIN_TOKEN_MAX];
	size_t token_size;
	int error;

	/* A new user ID and client data hash. */
	memset(&request, 0, sizeof(request));
	error = pk_crypto_random(user_id, sizeof(user_id));
	if (error == 0)
		error = pk_crypto_random(request.client_data_hash, sizeof(request.client_data_hash));
	if (error != 0)
		return fidoctl_fail("random", error, NULL);
	request.rp_id = rp_id;
	request.user_id = user_id;
	request.user_id_size = sizeof(user_id);
	request.user_name = user;

	/* The PIN's token, when the user is to be verified. */
	if (use_pin) {
		error = fidoctl_token(key, PK_PERMISSION_MAKE_CREDENTIAL, rp_id, token, &token_size);
		if (error != 0)
			return 1;
		request.pin_token = token;
		request.pin_token_size = token_size;
		request.pin_protocol = key->protocol;
	}

	/* The credential (the key asks for a touch). */
	fidoctl_touch_asked = 0;
	error = pk_ctap2_make_credential(&key->device, &request, &credential);
	pk_crypto_wipe(token, sizeof(token));
	if (error != 0)
		return fidoctl_fail("MakeCredential", error, key);

	/* Succeeded: what the verifier keeps. */
	fidoctl_hex_print("credential", credential.id, credential.id_size);
	fidoctl_hex_print("public-key", credential.cose_key, credential.cose_key_size);
	fidoctl_hex_print("user-id", user_id, sizeof(user_id));
	printf("sign-count %lu\n", (unsigned long)credential.sign_count);
	printf("flags 0x%02x\n", credential.flags);
	return 0;
}

/* Asks the key for an assertion of a credential over a new client data hash, and prints it. */
static int
fidoctl_assert(
	struct fidoctl_key *key,
	int use_pin,
	int silent,
	const char *rp_id,
	const char *credential)
{
	struct pk_assertion_request request;
	struct pk_assertion_reply reply;
	const uint8_t *allow[1];
	size_t allow_sizes[1];
	uint8_t id[PK_CREDENTIAL_ID_MAX];
	uint8_t token[PK_PIN_TOKEN_MAX];
	size_t id_size;
	size_t token_size;
	int error;

	/* The credential allowed. */
	error = fidoctl_hex_read(credential, id, sizeof(id), &id_size);
	if (error != 0)
		return fidoctl_fail("the credential", error, NULL);
	allow[0] = id;
	allow_sizes[0] = id_size;

	/* The question: the user present unless asked silent, over a new client data hash. */
	memset(&request, 0, sizeof(request));
	request.rp_id = rp_id;
	request.presence = 1;
	if (silent)
		request.presence = 0;
	request.allow_ids = allow;
	request.allow_sizes = allow_sizes;
	request.allow_count = 1U;
	error = pk_crypto_random(request.client_data_hash, sizeof(request.client_data_hash));
	if (error != 0)
		return fidoctl_fail("random", error, NULL);

	/* The PIN's token, when the user is to be verified. */
	if (use_pin) {
		error = fidoctl_token(key, PK_PERMISSION_GET_ASSERTION, rp_id, token, &token_size);
		if (error != 0)
			return 1;
		request.pin_token = token;
		request.pin_token_size = token_size;
		request.pin_protocol = key->protocol;
	}

	/* The assertion (the key asks for a touch). */
	fidoctl_touch_asked = 0;
	error = pk_ctap2_get_assertion(&key->device, &request, &reply);
	pk_crypto_wipe(token, sizeof(token));
	if (error != 0)
		return fidoctl_fail("GetAssertion", error, key);

	/* Succeeded: what verify takes. */
	fidoctl_hex_print("credential", reply.credential_id, reply.credential_id_size);
	fidoctl_hex_print("client-data-hash", request.client_data_hash, sizeof(request.client_data_hash));
	fidoctl_hex_print("auth-data", reply.auth_data, reply.auth_data_size);
	fidoctl_hex_print("signature", reply.signature, reply.signature_size);

	/* The flags the key set (UP 0x01, UV 0x04), after the relying party's hash. */
	if (reply.auth_data_size > PK_SHA256_SIZE)
		printf("flags 0x%02x\n", reply.auth_data[PK_SHA256_SIZE]);
	return 0;
}

/*
 * Checks an assertion with the stored public key alone: the arguments are
 * the relying party, the credential, its COSE key, the client data hash,
 * the authenticator data and the signature.
 */
static int
fidoctl_verify(
	int silent,
	char **arguments)
{
	static uint8_t cose_key[FIDOCTL_BYTES_MAX];
	static uint8_t id[FIDOCTL_BYTES_MAX];
	static uint8_t auth_data[FIDOCTL_BYTES_MAX];
	static uint8_t signature[FIDOCTL_BYTES_MAX];
	struct pk_expectation expectation;
	struct pk_credential allowed;
	struct pk_assertion assertion;
	size_t cose_key_size;
	size_t id_size;
	size_t hash_size;
	size_t auth_data_size;
	size_t signature_size;
	size_t matched;
	uint32_t sign_count;
	int error;

	/* The bytes. */
	memset(&expectation, 0, sizeof(expectation));
	error = fidoctl_hex_read(arguments[1], id, sizeof(id), &id_size);
	if (error == 0)
		error = fidoctl_hex_read(arguments[2], cose_key, sizeof(cose_key), &cose_key_size);
	if (error == 0)
		error = fidoctl_hex_read(arguments[3], expectation.client_data_hash, sizeof(expectation.client_data_hash), &hash_size);
	if (error == 0)
		error = fidoctl_hex_read(arguments[4], auth_data, sizeof(auth_data), &auth_data_size);
	if (error == 0)
		error = fidoctl_hex_read(arguments[5], signature, sizeof(signature), &signature_size);
	if (error == 0 && hash_size != PK_SHA256_SIZE)
		error = EINVAL;
	if (error != 0)
		return fidoctl_fail("the arguments", error, NULL);

	/* What is expected: the relying party, the user present (unless silent), this credential. */
	allowed.id = id;
	allowed.id_size = id_size;
	allowed.cose_key = cose_key;
	allowed.cose_key_size = cose_key_size;
	allowed.sign_count = 0U;
	expectation.rp_id = arguments[0];
	expectation.required_flags = PK_FLAG_UP;
	if (silent)
		expectation.required_flags = 0U;
	expectation.credentials = &allowed;
	expectation.credential_count = 1U;

	/* What the key answered. */
	assertion.credential_id = id;
	assertion.credential_id_size = id_size;
	assertion.auth_data = auth_data;
	assertion.auth_data_size = auth_data_size;
	assertion.signature = signature;
	assertion.signature_size = signature_size;

	/* Checked. */
	error = pk_verify_assertion(&expectation, &assertion, &matched, &sign_count);
	if (error != 0)
		return fidoctl_fail("verify", error, NULL);

	/* Succeeded: the count to store. */
	printf("verified sign-count %lu\n", (unsigned long)sign_count);
	return 0;
}

/* Lists the credentials the key keeps of its own, by relying party, and how many it holds and has room for. */
static int
fidoctl_list_credentials(
	struct fidoctl_key *key)
{
	struct pk_manage_token authority;
	struct pk_manage_counts counts;
	struct pk_manage_party *parties;
	uint8_t token[PK_PIN_TOKEN_MAX];
	size_t token_size;
	uint32_t party_count;
	uint32_t index;
	int flushed;
	int failed;
	int status;
	int error;

	/* A key that can list, with a PIN to authorize it. */
	error = fidoctl_manage_ready(key);
	if (error != 0)
		return 1;

	/* The token names no relying party: the listing reaches all of them. */
	parties = NULL;
	party_count = 0U;
	status = 1;
	error = fidoctl_token(key, PK_PERMISSION_CREDENTIAL_MANAGEMENT, NULL, token, &token_size);
	if (error != 0)
		goto out;
	authority.protocol = key->protocol;
	authority.bytes = token;
	authority.size = token_size;

	/* How many the key holds. */
	error = pk_ctap2_manage_counts(&key->device, &authority, &counts);
	if (error != 0) {
		status = fidoctl_manage_fail("getCredsMetadata", error, key);
		goto out;
	}

	/* Every relying party, all read before any credential (the key keeps one enumeration at a time). */
	error = fidoctl_read_parties(key, &authority, &parties, &party_count);
	if (error != 0) {
		status = fidoctl_manage_fail("enumerateRPs", error, key);
		goto out;
	}

	/* Each party's credentials, printed as they are read; a list that stops says so. */
	for (index = 0U; index < party_count; index++) {
		error = fidoctl_print_party_credentials(key, &authority, &parties[index]);
		if (error != 0) {
			status = fidoctl_manage_fail("enumerateCredentials", error, key);
			fprintf(stderr, "fidoctl: the list is not complete\n");
			goto out;
		}
	}

	/* The key's own counts, which may count what is not listed. */
	printf("stored %lu\n", (unsigned long)counts.stored);
	printf("room %lu\n", (unsigned long)counts.room);

	/* A list that could not all be written is not a success. */
	flushed = fflush(stdout);
	failed = ferror(stdout);
	if (flushed != 0 || failed != 0) {
		fprintf(stderr, "fidoctl: the list could not be written\n");
		goto out;
	}
	status = 0;

out:
	/* The token forgotten, the list given back. */
	pk_crypto_wipe(token, sizeof(token));
	free(parties);
	return status;
}

/* Prints a relying party and each of its credentials as they are read.  Returns 0 or an errno value. */
static int
fidoctl_print_party_credentials(
	struct fidoctl_key *key,
	const struct pk_manage_token *token,
	const struct pk_manage_party *party)
{
	struct pk_manage_credential credential;
	uint32_t total;
	uint32_t index;
	int error;

	/* The party's line, then the first of its credentials, by the hash the key gave. */
	fidoctl_print_party(stdout, party);
	error = pk_ctap2_manage_first_credential(&key->device, token, party->hash, &credential, &total);
	if (error != 0)
		return error;

	/* Each credential, the next one asked for while the key has more. */
	for (index = 0U; index < total; index++) {
		fidoctl_print_credential(stdout, &credential);
		if (index + 1U == total)
			break;
		error = pk_ctap2_manage_next_credential(&key->device, &credential);
		if (error != 0)
			return error;
	}

	/* Succeeded: the party's credentials are printed. */
	return 0;
}

/*
 * Deletes one credential of the key, named by its ID: found first, shown and
 * asked about unless yes, then deleted with one command.
 */
static int
fidoctl_delete_credential(
	struct fidoctl_key *key,
	const uint8_t *id,
	size_t id_size,
	int yes)
{
	struct pk_manage_token authority;
	struct pk_manage_party party;
	struct pk_manage_credential credential;
	uint8_t token[PK_PIN_TOKEN_MAX];
	size_t token_size;
	int answered;
	int agreed;
	int status;
	int error;

	/* A key that can delete, with a PIN to authorize it. */
	error = fidoctl_manage_ready(key);
	if (error != 0)
		return 1;

	/* The token names no relying party: the credential's one is not known yet. */
	status = 1;
	error = fidoctl_token(key, PK_PERMISSION_CREDENTIAL_MANAGEMENT, NULL, token, &token_size);
	if (error != 0)
		goto out;
	authority.protocol = key->protocol;
	authority.bytes = token;
	authority.size = token_size;

	/* The credential, to say what it is before it goes. */
	error = fidoctl_find_credential(key, &authority, id, id_size, &party, &credential);
	if (error == ENOENT) {
		fprintf(stderr, "fidoctl: this security key does not hold that credential\n");
		goto out;
	}
	if (error != 0) {
		status = fidoctl_manage_fail("find the credential", error, key);
		fprintf(stderr, "fidoctl: nothing was deleted\n");
		goto out;
	}

	/* The user's word, unless it was given on the command line. */
	if (!yes) {
		agreed = fidoctl_ask_delete(&party, &credential);
		if (!agreed) {
			fprintf(stderr, "fidoctl: nothing was deleted\n");
			goto out;
		}
	}

	/* Deleted: the command is sent once, whatever comes of it. */
	error = pk_ctap2_manage_delete(&key->device, &authority, id, id_size);
	if (error != 0) {
		/* Whether the key answered with a status of its own (the credential stays), or the answer is unknown. */
		answered = 0;
		if (error == EPROTO && key->device.last_status != PK_CTAP2_OK)
			answered = 1;
		if (answered && key->device.last_status == PK_CTAP2_PIN_AUTH_INVALID) {
			fprintf(stderr, "fidoctl: the PIN is no longer valid; nothing was deleted, run the command again\n");
		} else if (answered && key->device.last_status == PK_CTAP2_NO_CREDENTIALS) {
			fprintf(stderr, "fidoctl: this security key does not hold that credential\n");
		} else {
			(void)fidoctl_fail("delete-credential", error, key);
			if (!answered)
				fprintf(stderr, "fidoctl: the credential may or may not have been deleted; check with \"fidoctl list-credentials\"\n");
		}
		goto out;
	}

	/* Succeeded: the credential is gone. */
	fidoctl_hex_write(stdout, "deleted", id, id_size);
	status = 0;

out:
	/* The token forgotten. */
	pk_crypto_wipe(token, sizeof(token));
	return status;
}

/*
 * Tells whether the key can list and delete its credentials, before a PIN is
 * asked for.  Returns 0, or 1 after printing why it cannot.
 */
static int
fidoctl_manage_ready(
	const struct fidoctl_key *key)
{
	/* Credential management, and a token with permissions under a PIN protocol. */
	if ((key->info.options & PK_OPTION_CRED_MGMT) == 0U ||
	    (key->info.options & PK_OPTION_PIN_UV_TOKEN) == 0U ||
	    key->protocol == 0U) {
		fprintf(stderr, "fidoctl: this security key cannot list its credentials\n");
		return 1;
	}

	/* A PIN, which authorizes it. */
	if ((key->info.options & PK_OPTION_CLIENT_PIN_SET) == 0U) {
		fprintf(stderr, "fidoctl: this security key has no PIN; set one with \"fidoctl set-pin\"\n");
		return 1;
	}

	/* A key that gives no token before its PIN is changed. */
	if (key->info.force_pin_change) {
		fprintf(stderr, "fidoctl: the PIN of this security key must be changed first; use \"fidoctl change-pin\"\n");
		return 1;
	}

	/* Succeeded: it can. */
	return 0;
}

/*
 * Reads every relying party the key holds credentials of into a list the
 * caller frees (NULL and 0 when there is none).  Returns 0 or an errno value.
 */
static int
fidoctl_read_parties(
	struct fidoctl_key *key,
	const struct pk_manage_token *token,
	struct pk_manage_party **parties,
	uint32_t *count)
{
	struct pk_manage_party first;
	struct pk_manage_party *list;
	uint32_t total;
	uint32_t index;
	int error;

	/* The first one, and how many there are. */
	*parties = NULL;
	*count = 0U;
	error = pk_ctap2_manage_first_party(&key->device, token, &first, &total);
	if (error != 0)
		return error;
	if (total == 0U)
		return 0;

	/* Room for all of them (the library bounds the total). */
	list = calloc(total, sizeof(*list));
	if (list == NULL)
		return ENOMEM;
	list[0] = first;

	/* The others. */
	for (index = 1U; index < total; index++) {
		error = pk_ctap2_manage_next_party(&key->device, &list[index]);
		if (error != 0) {
			free(list);
			return error;
		}
	}

	/* Succeeded: the list is the caller's. */
	*parties = list;
	*count = total;
	return 0;
}

/*
 * Finds a credential of the key by its ID, with the relying party it is of
 * (the first one, should two have it).  Returns 0, ENOENT when the key does
 * not hold it, or another errno value.
 */
static int
fidoctl_find_credential(
	struct fidoctl_key *key,
	const struct pk_manage_token *token,
	const uint8_t *id,
	size_t id_size,
	struct pk_manage_party *party,
	struct pk_manage_credential *credential)
{
	struct pk_manage_party *parties;
	uint32_t party_count;
	uint32_t total;
	uint32_t at;
	uint32_t index;
	int compared;
	int result;
	int error;

	/* Every relying party first. */
	error = fidoctl_read_parties(key, token, &parties, &party_count);
	if (error != 0)
		return error;

	/* Each party's credentials, until the ID is met. */
	result = ENOENT;
	for (at = 0U; at < party_count; at++) {
		error = pk_ctap2_manage_first_credential(&key->device, token, parties[at].hash, credential, &total);
		if (error != 0) {
			result = error;
			goto out;
		}
		for (index = 0U; index < total; index++) {
			/* The same ID, its bytes and its length. */
			compared = 1;
			if (credential->id_size == id_size)
				compared = memcmp(credential->id, id, id_size);
			if (compared == 0) {
				*party = parties[at];
				result = 0;
				goto out;
			}

			/* The next credential of the party, while there is one. */
			if (index + 1U == total)
				break;
			error = pk_ctap2_manage_next_credential(&key->device, credential);
			if (error != 0) {
				result = error;
				goto out;
			}
		}
	}

out:
	/* The list given back. */
	free(parties);
	return result;
}

/*
 * Writes a relying party's lines: its ID as it may be shown, followed by its
 * hash when that ID is not the one the hash names; or the hash alone when
 * there is nothing to show.
 */
static void
fidoctl_print_party(
	FILE *stream,
	const struct pk_manage_party *party)
{
	struct pk_crypto_part part;
	char clean[PK_MANAGE_PARTY_MAX + 1U];
	uint8_t hash[PK_SHA256_SIZE];
	int compared;
	int error;

	/* The ID without what must not reach a terminal. */
	fidoctl_clean_text(clean, sizeof(clean), party->id);
	if (clean[0] == '\0') {
		fidoctl_hex_write(stream, "site-hash", party->hash, sizeof(party->hash));
		return;
	}

	/* The ID. */
	fprintf(stream, "site %s\n", clean);

	/*
	 * The hash the key listed the credentials under is told as well when it is
	 * not of the ID shown (the key cut the ID, characters were left out, or
	 * the key's answer does not agree with itself).
	 */
	part.data = (const uint8_t *)clean;
	part.size = strlen(clean);
	compared = 1;
	error = pk_crypto_sha256(&part, 1U, hash);
	if (error == 0)
		compared = memcmp(hash, party->hash, sizeof(hash));
	if (compared != 0)
		fidoctl_hex_write(stream, "site-hash", party->hash, sizeof(party->hash));
}

/* Writes a credential's lines: its ID, then the user's names that are there. */
static void
fidoctl_print_credential(
	FILE *stream,
	const struct pk_manage_credential *credential)
{
	/* The ID, which starts every credential's lines. */
	fidoctl_hex_write(stream, "credential", credential->id, credential->id_size);

	/* The names, each only when it has something to show. */
	fidoctl_print_name(stream, "user", credential->user_name);
	fidoctl_print_name(stream, "display-name", credential->user_display_name);
}

/* Writes a line "NAME TEXT" of a key's text, and nothing when none of it can be shown. */
static void
fidoctl_print_name(
	FILE *stream,
	const char *name,
	const char *text)
{
	char clean[PK_USER_NAME_MAX + 1U];

	/* The text without what must not reach a terminal. */
	fidoctl_clean_text(clean, sizeof(clean), text);
	if (clean[0] == '\0')
		return;

	/* The line. */
	fprintf(stream, "%s %s\n", name, clean);
}

/*
 * Copies a key's UTF-8 text into size bytes (at least 1) without the
 * characters that could move a terminal's cursor, start a new line or hide
 * what a name says.
 */
static void
fidoctl_clean_text(
	char *clean,
	size_t size,
	const char *text)
{
	const unsigned char *bytes;
	size_t offset;
	size_t used;
	size_t length;
	size_t index;
	uint32_t point;
	int hidden;

	/* Each character in turn. */
	bytes = (const unsigned char *)text;
	offset = 0U;
	used = 0U;
	while (bytes[offset] != '\0') {
		/* How long the character is, and the bits its first byte gives. */
		if (bytes[offset] < 0x80U) {
			length = 1U;
			point = bytes[offset];
		} else if (bytes[offset] < 0xe0U) {
			length = 2U;
			point = bytes[offset] & 0x1fU;
		} else if (bytes[offset] < 0xf0U) {
			length = 3U;
			point = bytes[offset] & 0x0fU;
		} else {
			length = 4U;
			point = bytes[offset] & 0x07U;
		}

		/* Six more bits of each byte that continues it; a text cut short ends the character there. */
		for (index = 1U; index < length; index++) {
			if ((bytes[offset + index] & 0xc0U) != 0x80U)
				break;
			point = (point << 6) | (bytes[offset + index] & 0x3fU);
		}
		length = index;

		/* Whether it is one of the characters not shown. */
		hidden = 0;
		for (index = 0U; index < sizeof(fidoctl_hidden) / sizeof(fidoctl_hidden[0]); index++) {
			if (point >= fidoctl_hidden[index].first && point <= fidoctl_hidden[index].last)
				hidden = 1;
		}

		/* Kept when it is to be shown and the room holds it with the NUL. */
		if (!hidden && used + length < size) {
			memcpy(clean + used, bytes + offset, length);
			used += length;
		}
		offset += length;
	}

	/* The end. */
	clean[used] = '\0';
}

/*
 * Shows a credential to be deleted and asks for "yes".  Returns 1 for
 * exactly that line, else 0.
 */
static int
fidoctl_ask_delete(
	const struct pk_manage_party *party,
	const struct pk_manage_credential *credential)
{
	char line[16];
	char *got;
	char *end;
	int character;
	int compared;
	int flushed;
	int ended;

	/* What was typed before the question is no answer to it; when it cannot be dropped, nothing is deleted. */
	flushed = tcflush(STDIN_FILENO, TCIFLUSH);
	if (flushed != 0) {
		(void)fidoctl_fail("drop the input typed ahead", errno, NULL);
		return 0;
	}

	/* What would go, and the question. */
	fidoctl_print_party(stderr, party);
	fidoctl_print_credential(stderr, credential);
	fprintf(stderr, "Deleting it means that this security key can no longer log in to this account.\n");
	fprintf(stderr, "Type \"yes\" to delete it: ");

	/* The answer's line. */
	got = fgets(line, (int)sizeof(line), stdin);
	if (got == NULL)
		return 0;

	/* A line too long, or ended with no end of line: the rest is dropped, and it is no "yes". */
	end = strchr(line, '\n');
	if (end == NULL) {
		ended = feof(stdin);
		if (!ended) {
			character = getchar();
			while (character != EOF && character != '\n')
				character = getchar();
		}
		return 0;
	}

	/* Exactly "yes". */
	compared = strcmp(line, "yes\n");
	if (compared != 0)
		return 0;

	/* Succeeded: the user agreed. */
	return 1;
}

/* Writes a line "NAME HEX" to a stream. */
static void
fidoctl_hex_write(
	FILE *stream,
	const char *name,
	const uint8_t *bytes,
	size_t size)
{
	size_t index;

	/* The name, then two digits a byte. */
	fprintf(stream, "%s ", name);
	for (index = 0U; index < size; index++)
		fprintf(stream, "%02x", bytes[index]);
	fprintf(stream, "\n");
}

/* Prints why a command on the key's credentials failed, a status that means something here in words; returns 1. */
static int
fidoctl_manage_fail(
	const char *step,
	int error,
	const struct fidoctl_key *key)
{
	uint8_t answered;

	/* The key's status, when it answered one. */
	answered = PK_CTAP2_OK;
	if (error == EPROTO)
		answered = key->device.last_status;

	/* The statuses that mean something here. */
	switch (answered) {
	case PK_CTAP2_PIN_AUTH_INVALID:
		fprintf(stderr, "fidoctl: the PIN is no longer valid for this command; run it again\n");
		return 1;
	case PK_CTAP2_PIN_REQUIRED:
	case PK_CTAP2_UNAUTHORIZED_PERMISSION:
		fprintf(stderr, "fidoctl: the key does not allow this command\n");
		return 1;
	default:
		break;
	}

	/* Anything else as the other commands say it. */
	return fidoctl_fail(step, error, key);
}

/*
 * Reads the PIN from standard input and gets a token of the permissions for
 * the relying party.  Returns 0, or an errno value after printing why.
 */
static int
fidoctl_token(
	struct fidoctl_key *key,
	unsigned permissions,
	const char *rp_id,
	uint8_t *token,
	size_t *token_size)
{
	char pin[FIDOCTL_PIN_LINE];
	int error;

	/* The PIN. */
	error = fidoctl_read_pin("PIN: ", pin, sizeof(pin));
	if (error != 0) {
		(void)fidoctl_fail("the PIN", error, NULL);
		return error;
	}

	/* The token, and the PIN forgotten. */
	*token_size = PK_PIN_TOKEN_MAX;
	error = pk_ctap2_pin_token(&key->device, &key->info, key->protocol, pin, permissions, rp_id, token, token_size);
	pk_crypto_wipe(pin, sizeof(pin));
	if (error != 0) {
		(void)fidoctl_fail("the PIN's token", error, key);
		return error;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Reads one line of standard input as a PIN, without its line end.  On a
 * terminal the prompt is shown and the PIN is typed without echo
 * (ws177-p006).  The PIN must keep CTAP2's rule, checked before the key is
 * asked: at least 4 characters and at most 63 bytes.  Returns 0, or EINVAL
 * for no line, a line longer than the buffer (its rest is read and
 * dropped) or a PIN that breaks the rule (said on standard error).
 */
static int
fidoctl_read_pin(
	const char *prompt,
	char *pin,
	size_t size)
{
	struct sigaction ending;
	struct sigaction before[sizeof(fidoctl_endings) / sizeof(fidoctl_endings[0])];
	struct termios quiet;
	char *line;
	size_t length;
	size_t index;
	int terminal;
	int guarded;
	int hidden;
	int got;
	int character;
	int valid;

	/* A terminal is asked with the prompt, its echo turned off for the line. */
	terminal = isatty(STDIN_FILENO);
	guarded = 0;
	hidden = 0;
	if (terminal) {
		fputs(prompt, stderr);
		got = tcgetattr(STDIN_FILENO, &fidoctl_terminal);
		if (got == 0) {
			/*
			 * A signal that would end the program puts the terminal back
			 * first; one that was ignored or handled stays as it was.
			 */
			memset(&ending, 0, sizeof(ending));
			ending.sa_handler = fidoctl_restore_terminal;
			sigemptyset(&ending.sa_mask);
			ending.sa_flags = SA_RESETHAND;
			for (index = 0U; index < sizeof(fidoctl_endings) / sizeof(fidoctl_endings[0]); index++) {
				(void)sigaction(fidoctl_endings[index], NULL, &before[index]);
				if (before[index].sa_handler == SIG_DFL)
					(void)sigaction(fidoctl_endings[index], &ending, NULL);
			}
			guarded = 1;

			/* The echo off for the line. */
			quiet = fidoctl_terminal;
			quiet.c_lflag &= ~(tcflag_t)ECHO;
			got = tcsetattr(STDIN_FILENO, TCSAFLUSH, &quiet);
			if (got == 0)
				hidden = 1;
		}
	}

	/* The line, and the echo back as it was. */
	line = fgets(pin, (int)size, stdin);
	if (hidden) {
		(void)tcsetattr(STDIN_FILENO, TCSAFLUSH, &fidoctl_terminal);
		fputc('\n', stderr);
	}

	/* The signals as they were, the terminal no longer in need of them. */
	if (guarded) {
		for (index = 0U; index < sizeof(fidoctl_endings) / sizeof(fidoctl_endings[0]); index++)
			(void)sigaction(fidoctl_endings[index], &before[index], NULL);
	}

	/* No line at all. */
	if (line == NULL)
		return EINVAL;

	/* A line longer than the buffer: its rest is dropped, and it is not a PIN. */
	length = strcspn(pin, "\r\n");
	if (pin[length] == '\0' && length + 1U == size) {
		character = getchar();
		while (character != EOF && character != '\n')
			character = getchar();
		pk_crypto_wipe(pin, size);
		fprintf(stderr, "fidoctl: a PIN is at most 63 bytes\n");
		return EINVAL;
	}

	/* Without its line end. */
	pin[length] = '\0';

	/* CTAP2's rule. */
	valid = fidoctl_pin_valid(pin);
	if (!valid) {
		pk_crypto_wipe(pin, size);
		fprintf(stderr, "fidoctl: a PIN is 4 to 63 bytes, at least 4 characters\n");
		return EINVAL;
	}

	/* Succeeded. */
	return 0;
}

/* Puts the terminal back before a signal ends the program. */
static void
fidoctl_restore_terminal(
	int number)
{
	/* The terminal as it was, then the signal once more, which now has its usual effect (SA_RESETHAND). */
	(void)tcsetattr(STDIN_FILENO, TCSAFLUSH, &fidoctl_terminal);
	(void)raise(number);
}

/*
 * Tells whether a PIN keeps CTAP2's rule (authenticatorClientPIN): at most
 * 63 bytes of UTF-8 and at least 4 characters (code points).  Returns 1 or
 * 0.
 */
static int
fidoctl_pin_valid(
	const char *pin)
{
	size_t length;
	size_t index;
	size_t characters;
	unsigned char byte;

	/* At most 63 bytes. */
	length = strlen(pin);
	if (length > 63U)
		return 0;

	/* The characters: each byte that is not a UTF-8 continuation starts one. */
	characters = 0U;
	for (index = 0U; index < length; index++) {
		byte = (unsigned char)pin[index];
		if ((byte & 0xc0U) != 0x80U)
			characters++;
	}

	/* At least 4. */
	if (characters < 4U)
		return 0;

	/* Succeeded: it keeps the rule. */
	return 1;
}

/*
 * Reads hexadecimal into at most capacity bytes.  Returns 0, or EINVAL for
 * an odd length, a character that is not a digit, or too many bytes.
 */
static int
fidoctl_hex_read(
	const char *text,
	uint8_t *bytes,
	size_t capacity,
	size_t *size)
{
	unsigned high;
	unsigned low;
	size_t length;
	size_t index;
	int error;

	/* An even number of digits that fits. */
	length = strlen(text);
	if (length % 2U != 0U || length / 2U > capacity)
		return EINVAL;

	/* Two digits a byte. */
	for (index = 0U; index < length / 2U; index++) {
		error = fidoctl_hex_digit(text[2U * index], &high);
		if (error == 0)
			error = fidoctl_hex_digit(text[2U * index + 1U], &low);
		if (error != 0)
			return EINVAL;
		bytes[index] = (uint8_t)(high << 4 | low);
	}

	/* Succeeded. */
	*size = length / 2U;
	return 0;
}

/* Reads one hexadecimal digit.  Returns 0, or EINVAL for another character. */
static int
fidoctl_hex_digit(
	char digit,
	unsigned *value)
{
	/* 0 to 9, a to f, A to F. */
	if (digit >= '0' && digit <= '9') {
		*value = (unsigned)(digit - '0');
		return 0;
	}

	/* The small letters. */
	if (digit >= 'a' && digit <= 'f') {
		*value = (unsigned)(digit - 'a' + 10);
		return 0;
	}

	/* The capitals. */
	if (digit >= 'A' && digit <= 'F') {
		*value = (unsigned)(digit - 'A' + 10);
		return 0;
	}

	/* Not a digit. */
	return EINVAL;
}

/* Prints a line "NAME HEX". */
static void
fidoctl_hex_print(
	const char *name,
	const uint8_t *bytes,
	size_t size)
{
	/* The same line on standard output. */
	fidoctl_hex_write(stdout, name, bytes, size);
}

/* Tells the user, once a command, that the key waits for a touch. */
static void
fidoctl_keepalive(
	void *context,
	uint8_t status)
{
	/* Only the wait for the user, once. */
	(void)context;
	if (status != PK_HID_KEEPALIVE_UP_NEEDED || fidoctl_touch_asked)
		return;
	fidoctl_touch_asked = 1;
	fprintf(stderr, "fidoctl: touch the security key\n");
}

/* Prints why a step failed (with the key's CTAP2 status when it answered one); returns the exit status 1. */
static int
fidoctl_fail(
	const char *step,
	int error,
	const struct fidoctl_key *key)
{
	/* The status the key answered, or the error alone (also the transport's EPROTO, which comes with no status). */
	if (error == EPROTO && key != NULL && key->device.last_status != PK_CTAP2_OK)
		fprintf(stderr, "fidoctl: %s: the key answered 0x%02x\n", step, key->device.last_status);
	else
		fprintf(stderr, "fidoctl: %s: %s\n", step, strerror(error));
	return 1;
}

/* Prints how the program is used; returns the exit status 2. */
static int
fidoctl_usage(void)
{
	/* The commands. */
	fprintf(stderr,
		"usage: fidoctl list\n"
		"       fidoctl [-d NODE] info | set-pin | change-pin\n"
		"       fidoctl [-d NODE] [-p] register RP USER\n"
		"       fidoctl [-d NODE] [-p] [-s] assert RP CREDENTIAL\n"
		"       fidoctl [-d NODE] list-credentials\n"
		"       fidoctl [-d NODE] [-y] delete-credential ID\n"
		"       fidoctl [-s] verify RP CREDENTIAL KEY CLIENT-DATA-HASH AUTH-DATA SIGNATURE\n");
	return 2;
}
