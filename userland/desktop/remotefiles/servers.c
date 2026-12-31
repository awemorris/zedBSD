/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The list of servers (servers.h).  The file is one JSON object,
 * {"version":1,"servers":[...]}.  It is written whole, to a new file beside it
 * that replaces it only when it is on the disk.  A file that cannot be read,
 * or that holds a registration that breaks the rules, leaves the list broken:
 * nothing of it is used and nothing is written over it.
 */

#include "userland/desktop/remotefiles/servers.h"

#include "userland/desktop/libonline/json.h"
#include "userland/desktop/remotefiles/names.h"

#include <keiland/keiland_secret.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* The version of the file. */
#define SERVERS_VERSION		1

/* The largest file that is read; 32 registrations take far less. */
#define SERVERS_FILE_MOST	(1024U * 1024U)

/* The longest name of a directory a server is shown in. */
#define SERVERS_NAME_MOST	240U

/* The last number a taken usual name is tried with. */
#define SERVERS_NUMBER_MOST	99

/* The port of SFTP when a place names none, as it stands in a label. */
#define SERVERS_SFTP_PORT	22U

static int servers_read_file(const char *path, char **bytes, size_t *length);
static int servers_parse(const char *bytes, size_t length, struct rf_servers *servers);
static int servers_parse_entry(struct rf_servers *servers, struct mj_value *object);
static int servers_check(const struct rf_registration *entry, const char **field);
static int servers_text_fine(const char *text);
static unsigned servers_continuations(unsigned char lead, unsigned char *lowest, unsigned char *highest);
static int servers_name_taken(const struct rf_servers *servers, const char *name, const struct rf_registration *except);
static int servers_names_match(const char *left, const char *right);
static void servers_usual_name(struct rf_registration *entry);
static int servers_number_name(const struct rf_servers *servers, struct rf_registration *entry, const struct rf_registration *except);
static size_t servers_cut(const char *text, size_t most);
static int servers_new_id(const struct rf_servers *servers, char id[RF_SERVER_ID_SIZE]);
static int servers_write(const struct rf_servers *servers, char **text, size_t *length);
static int servers_make_folders(const char *path);
static int servers_replace_file(const char *path, const char *text, size_t length);
static int servers_write_all(int descriptor, const char *text, size_t length);
static int servers_sync_folder(const char *path);
static int servers_get_text(struct mj_value *object, const char *key, char *out, size_t size);
static int servers_get_flag(struct mj_value *object, const char *key, int *flag);

/*
 * Reads the list from its file.  A missing file is an empty list; a file that
 * cannot be read leaves the list empty and broken.
 */
int
rf_servers_load(
	const char *path,
	struct rf_servers *servers)
{
	char *bytes;
	size_t length;
	int error;

	/* Starts with an empty list. */
	memset(servers, 0, sizeof(*servers));

	/* Reads the whole file; no file at all is no server. */
	bytes = NULL;
	length = 0U;
	error = servers_read_file(path, &bytes, &length);
	if (error == ENOENT)
		return 0;
	if (error != 0) {
		servers->broken = 1;
		return error;
	}

	/* Takes every registration out of the text. */
	error = servers_parse(bytes, length, servers);
	free(bytes);
	if (error != 0) {
		/* A part of a list would be taken for the whole one. */
		memset(servers, 0, sizeof(*servers));
		servers->broken = 1;
		return error;
	}

	/* Succeeded: servers holds the list of the file. */
	return 0;
}

/*
 * Writes the list to its file, replacing it in one step.
 */
int
rf_servers_save(
	const char *path,
	const struct rf_servers *servers)
{
	char *text;
	size_t length;
	int error;

	/* A list that could not be read is never written over its file. */
	if (servers->broken != 0)
		return EIO;

	/* Writes the list as JSON in memory. */
	text = NULL;
	length = 0U;
	error = servers_write(servers, &text, &length);
	if (error != 0)
		return error;

	/* Makes the directory of the file when it is missing. */
	error = servers_make_folders(path);
	if (error != 0) {
		free(text);
		return error;
	}

	/* Puts the new file in place of the old one. */
	error = servers_replace_file(path, text, length);
	free(text);
	if (error != 0)
		return error;

	/* Succeeded: the list is on the disk. */
	return 0;
}

/*
 * Finds a registration by its id.
 */
struct rf_registration *
rf_servers_find(
	struct rf_servers *servers,
	const char *id)
{
	size_t index;
	int same;

	/* Looks at each registration. */
	for (index = 0; index < servers->count; index++) {
		/* The id names one registration only. */
		same = strcmp(servers->entries[index].id, id);
		if (same == 0)
			return &servers->entries[index];
	}

	/* No registration has the id. */
	return NULL;
}

/*
 * Adds a new registration or replaces the one with the same id.
 */
int
rf_servers_put(
	struct rf_servers *servers,
	struct rf_registration *entry,
	const char **field)
{
	const char *wrong;
	struct rf_registration *existing;
	int added;
	int unnamed;
	int taken;
	int error;

	/* Nothing is wrong yet. */
	if (field != NULL)
		*field = "";

	/* A list that could not be read is not changed. */
	if (servers->broken != 0)
		return EIO;

	/* Finds the registration that is replaced, if one is. */
	added = 0;
	existing = NULL;
	if (entry->id[0] == '\0') {
		added = 1;
	} else {
		existing = rf_servers_find(servers, entry->id);
		if (existing == NULL)
			return ENOENT;
	}

	/* A server without a name of the user gets its usual one. */
	unnamed = 0;
	if (entry->name[0] == '\0') {
		unnamed = 1;
		servers_usual_name(entry);
	}

	/* Refuses a registration that breaks the rules. */
	wrong = "";
	error = servers_check(entry, &wrong);
	if (error != 0) {
		if (field != NULL)
			*field = wrong;
		return error;
	}

	/* Two servers cannot be shown in one directory. */
	taken = servers_name_taken(servers, entry->name, existing);
	if (taken != 0) {
		/* Only a name the program chose for a new one takes a number. */
		if (added == 0 || unnamed == 0) {
			if (field != NULL)
				*field = "name";
			return EEXIST;
		}

		/* Puts the first free number after the name. */
		error = servers_number_name(servers, entry, existing);
		if (error != 0) {
			if (field != NULL)
				*field = "name";
			return error;
		}
	}

	/* A new one goes to the end of the list with an id of its own. */
	if (added != 0) {
		if (servers->count >= RF_SERVERS_MOST)
			return ENOSPC;
		error = servers_new_id(servers, entry->id);
		if (error != 0)
			return error;
		servers->entries[servers->count] = *entry;
		servers->count++;
	} else {
		*existing = *entry;
	}

	/* Succeeded: the list holds the registration. */
	return 0;
}

/*
 * Checks a registration that is only tried.
 */
int
rf_registration_check(
	struct rf_registration *entry,
	const char **field)
{
	const char *wrong;
	int error;

	/* A server without a name of the user gets its usual one. */
	if (entry->name[0] == '\0')
		servers_usual_name(entry);

	/* The rules of every registration. */
	wrong = "";
	error = servers_check(entry, &wrong);
	if (field != NULL)
		*field = wrong;

	/* 0, or what is wrong. */
	return error;
}

/*
 * Takes a registration out of the list.
 */
int
rf_servers_remove(
	struct rf_servers *servers,
	const char *id)
{
	struct rf_registration *found;
	size_t index;
	size_t after;

	/* A list that could not be read is not changed. */
	if (servers->broken != 0)
		return EIO;

	/* Finds the registration. */
	found = rf_servers_find(servers, id);
	if (found == NULL)
		return ENOENT;

	/* Closes the gap, keeping the order of the others. */
	index = (size_t)(found - servers->entries);
	after = servers->count - index - 1U;
	memmove(found, found + 1, after * sizeof(*found));
	servers->count--;

	/* Clears the slot that is no longer used. */
	memset(&servers->entries[servers->count], 0, sizeof(servers->entries[0]));

	/* Succeeded: the registration is gone from the list. */
	return 0;
}

/*
 * Reads a registration from a JSON object.  Fields that are not there keep
 * their usual values, and fields that are not known are passed over.
 */
int
rf_registration_from_json(
	struct mj_value *object,
	struct rf_registration *entry)
{
	int64_t port;
	int error;

	/* The usual values: connect at login, keep the password. */
	memset(entry, 0, sizeof(*entry));
	entry->automatic = 1;
	entry->remember = 1;

	/* Only an object holds fields. */
	if (object == NULL || object->type != MJ_OBJECT)
		return EINVAL;

	/* The id and the name. */
	error = servers_get_text(object, "id", entry->id, sizeof(entry->id));
	if (error != 0)
		return error;
	error = servers_get_text(object, "name", entry->name, sizeof(entry->name));
	if (error != 0)
		return error;

	/* The place: the protocol, the host and who signs in. */
	error = servers_get_text(object, "scheme", entry->place.scheme, sizeof(entry->place.scheme));
	if (error != 0)
		return error;
	error = servers_get_text(object, "host", entry->place.host, sizeof(entry->place.host));
	if (error != 0)
		return error;
	error = servers_get_text(object, "user", entry->place.user, sizeof(entry->place.user));
	if (error != 0)
		return error;
	error = servers_get_text(object, "domain", entry->place.domain, sizeof(entry->place.domain));
	if (error != 0)
		return error;

	/* The share and the folder in it. */
	error = servers_get_text(object, "place", entry->place.place, sizeof(entry->place.place));
	if (error != 0)
		return error;
	error = servers_get_text(object, "folder", entry->place.folder, sizeof(entry->place.folder));
	if (error != 0)
		return error;

	/* The key file of SSH. */
	error = servers_get_text(object, "key_file", entry->key_file, sizeof(entry->key_file));
	if (error != 0)
		return error;

	/* The port, 0 for the usual one. */
	port = 0;
	error = ol_json_integer(object, "port", &port);
	if (error != 0 && error != ENOENT)
		return EINVAL;
	if (port < 0 || port > 65535)
		return EINVAL;
	entry->place.port = (unsigned)port;

	/* The three choices of the user. */
	error = servers_get_flag(object, "automatic", &entry->automatic);
	if (error != 0)
		return error;
	error = servers_get_flag(object, "remember", &entry->remember);
	if (error != 0)
		return error;
	error = servers_get_flag(object, "guest", &entry->guest);
	if (error != 0)
		return error;

	/* Succeeded: entry holds the registration. */
	return 0;
}

/*
 * Writes the fields of a registration into a JSON object.
 */
int
rf_registration_to_json(
	const struct rf_registration *entry,
	struct mj_value *object)
{
	int error;

	/* The id and the name. */
	error = ol_json_set_text(object, "id", entry->id);
	if (error != 0)
		return error;
	error = ol_json_set_text(object, "name", entry->name);
	if (error != 0)
		return error;

	/* The place: the protocol, the host and who signs in. */
	error = ol_json_set_text(object, "scheme", entry->place.scheme);
	if (error != 0)
		return error;
	error = ol_json_set_text(object, "host", entry->place.host);
	if (error != 0)
		return error;
	error = ol_json_set_integer(object, "port", (int64_t)entry->place.port);
	if (error != 0)
		return error;
	error = ol_json_set_text(object, "user", entry->place.user);
	if (error != 0)
		return error;
	error = ol_json_set_text(object, "domain", entry->place.domain);
	if (error != 0)
		return error;

	/* The share, the folder in it and the key file. */
	error = ol_json_set_text(object, "place", entry->place.place);
	if (error != 0)
		return error;
	error = ol_json_set_text(object, "folder", entry->place.folder);
	if (error != 0)
		return error;
	error = ol_json_set_text(object, "key_file", entry->key_file);
	if (error != 0)
		return error;

	/* The three choices of the user. */
	error = ol_json_set_boolean(object, "automatic", entry->automatic);
	if (error != 0)
		return error;
	error = ol_json_set_boolean(object, "remember", entry->remember);
	if (error != 0)
		return error;
	error = ol_json_set_boolean(object, "guest", entry->guest);
	if (error != 0)
		return error;

	/* Succeeded: object holds every field. */
	return 0;
}

/*
 * Writes the label of a secret.  Registrations that reach the same server as
 * the same user share one label.
 */
int
rf_registration_label(
	const struct rf_registration *entry,
	enum rf_ask_kind kind,
	const char *subject,
	char *label,
	size_t size)
{
	const char *user;
	const char *at;
	unsigned port;
	int user_length;
	int sftp;
	int written;

	/* A key file's passphrase belongs to the key file, not to a server. */
	if (kind == RF_ASK_PASSPHRASE) {
		if (subject == NULL || subject[0] == '\0')
			return EINVAL;
		written = snprintf(label, size, "remotefiles key %s", subject);
	} else if (kind == RF_ASK_PASSWORD) {
		/* The user of the place, else the one the question asks about ("user@host"). */
		user = entry->place.user;
		user_length = (int)strlen(user);
		if (user_length == 0 && subject != NULL) {
			at = strrchr(subject, '@');
			if (at != NULL) {
				user = subject;
				user_length = (int)(at - subject);
			}
		}

		/* SFTP names its port; SMB names its domain. */
		sftp = strcmp(entry->place.scheme, "sftp");
		if (sftp == 0) {
			port = entry->place.port;
			if (port == 0U)
				port = SERVERS_SFTP_PORT;
			written = snprintf(label, size, "remotefiles sftp://%.*s@%s:%u", user_length, user, entry->place.host, port);
		} else {
			written = snprintf(label, size, "remotefiles smb://%s;%.*s@%s", entry->place.domain, user_length, user, entry->place.host);
		}
	} else {
		/* A server's key or certificate is not a secret that is kept here. */
		return EINVAL;
	}

	/* A label that was cut would name something else. */
	if (written < 0 || (size_t)written >= size || (size_t)written >= KL_SECRET_LABEL_MAX)
		return ENAMETOOLONG;

	/* Succeeded: label names the secret. */
	return 0;
}

/*
 * Tells whether an id is 16 hexadecimal digits in lower case.
 */
int
rf_servers_id_fine(
	const char *id)
{
	size_t index;

	/* One digit at a time. */
	for (index = 0; index < RF_SERVER_ID_SIZE - 1U; index++) {
		if (id[index] >= '0' && id[index] <= '9')
			continue;
		if (id[index] >= 'a' && id[index] <= 'f')
			continue;
		return 0;
	}

	/* Nothing may follow the sixteenth. */
	if (id[index] != '\0')
		return 0;

	/* The id is fine. */
	return 1;
}

/* Reads the whole file, refusing what is not a regular file of a usual size. */
static int
servers_read_file(
	const char *path,
	char **bytes,
	size_t *length)
{
	struct stat status;
	char *made;
	size_t size;
	size_t used;
	ssize_t count;
	int descriptor;
	int error;

	/* Opens without waiting, so that a pipe in its place cannot stop the daemon. */
	descriptor = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (descriptor < 0)
		return errno;

	/* Looks at what was opened. */
	error = fstat(descriptor, &status);
	if (error != 0) {
		error = errno;
		(void)close(descriptor);
		return error;
	}

	/* Only a regular file of a usual size is a list. */
	if (!S_ISREG(status.st_mode) ||
	    status.st_size < 0 ||
	    (uint64_t)status.st_size > SERVERS_FILE_MOST) {
		(void)close(descriptor);
		return EINVAL;
	}

	/* Makes room for the whole file and its NUL. */
	size = (size_t)status.st_size;
	made = malloc(size + 1U);
	if (made == NULL) {
		(void)close(descriptor);
		return ENOMEM;
	}

	/* Reads until the end of the file. */
	used = 0U;
	while (used < size) {
		count = read(descriptor, made + used, size - used);
		if (count == 0)
			break;
		if (count < 0) {
			if (errno == EINTR)
				continue;
			error = errno;
			free(made);
			(void)close(descriptor);
			return error;
		}

		used += (size_t)count;
	}

	/* The file is all in memory. */
	(void)close(descriptor);
	made[used] = '\0';
	*bytes = made;
	*length = used;

	/* Succeeded. */
	return 0;
}

/* Takes the registrations out of the text of the file. */
static int
servers_parse(
	const char *bytes,
	size_t length,
	struct rf_servers *servers)
{
	struct mj_value *root;
	struct mj_value *list;
	struct mj_value *object;
	int64_t version;
	int error;

	/* Parses the text; an empty file is not a list. */
	root = NULL;
	error = ol_json_parse(bytes, length, &root);
	if (error != 0)
		return error;

	/* Only this version of the file is understood. */
	version = 0;
	error = ol_json_integer(root, "version", &version);
	if (error != 0 || version != SERVERS_VERSION) {
		mj_free(root);
		return EINVAL;
	}

	/* The registrations are the elements of one array. */
	list = ol_json_array(root, "servers");
	if (list == NULL) {
		mj_free(root);
		return EINVAL;
	}

	/* Takes them in their order. */
	for (object = list->child; object != NULL; object = object->next) {
		error = servers_parse_entry(servers, object);
		if (error != 0) {
			mj_free(root);
			return error;
		}
	}

	/* Every registration was taken. */
	mj_free(root);

	/* Succeeded. */
	return 0;
}

/* Adds one registration of the file, refusing one that breaks the rules. */
static int
servers_parse_entry(
	struct rf_servers *servers,
	struct mj_value *object)
{
	struct rf_registration *entry;
	const char *field;
	struct rf_registration *twin;
	int fine;
	int taken;
	int error;

	/* The list holds no more than the status can show. */
	if (servers->count >= RF_SERVERS_MOST)
		return EINVAL;

	/* Reads it into the next free slot. */
	entry = &servers->entries[servers->count];
	error = rf_registration_from_json(object, entry);
	if (error != 0)
		return error;

	/* Each one has an id of its own. */
	fine = rf_servers_id_fine(entry->id);
	if (fine == 0)
		return EINVAL;
	twin = rf_servers_find(servers, entry->id);
	if (twin != NULL)
		return EINVAL;

	/* It keeps the rules of a registration. */
	field = "";
	error = servers_check(entry, &field);
	if (error != 0)
		return error;

	/* Its directory is its own. */
	taken = servers_name_taken(servers, entry->name, NULL);
	if (taken != 0)
		return EINVAL;

	/* The registration counts from now on. */
	servers->count++;

	/* Succeeded. */
	return 0;
}

/* Checks the rules of a registration and names the field that breaks them. */
static int
servers_check(
	const struct rf_registration *entry,
	const char **field)
{
	const char *texts[8];
	const char *names[8];
	size_t index;
	int fine;
	int sftp;
	int smb;
	int error;

	/* Only the protocols there are. */
	*field = "scheme";
	sftp = strcmp(entry->place.scheme, "sftp");
	smb = strcmp(entry->place.scheme, "smb");
	if (sftp != 0 && smb != 0)
		return EINVAL;

	/* Every text is UTF-8 without control characters. */
	texts[0] = entry->name;
	names[0] = "name";
	texts[1] = entry->place.host;
	names[1] = "host";
	texts[2] = entry->place.user;
	names[2] = "user";
	texts[3] = entry->place.domain;
	names[3] = "domain";
	texts[4] = entry->place.place;
	names[4] = "place";
	texts[5] = entry->place.folder;
	names[5] = "folder";
	texts[6] = entry->key_file;
	names[6] = "key_file";
	texts[7] = entry->id;
	names[7] = "id";

	/* Looks at each of them. */
	for (index = 0; index < 8U; index++) {
		*field = names[index];
		fine = servers_text_fine(texts[index]);
		if (fine == 0)
			return EINVAL;
	}

	/* There is no server without a host. */
	*field = "host";
	if (entry->place.host[0] == '\0')
		return EINVAL;

	/* A port is at most 65535. */
	*field = "port";
	if (entry->place.port > 65535U)
		return EINVAL;

	/* The name is one name of a directory that is not hidden. */
	*field = "name";
	error = rf_name_check(entry->name, SERVERS_NAME_MOST);
	if (error != 0)
		return EINVAL;
	if (entry->name[0] == '.')
		return EINVAL;

	/* SFTP has no share, no domain and no guest. */
	if (sftp == 0) {
		*field = "place";
		if (entry->place.place[0] != '\0')
			return EINVAL;
		*field = "domain";
		if (entry->place.domain[0] != '\0')
			return EINVAL;
		*field = "guest";
		if (entry->guest != 0)
			return EINVAL;
	}

	/* A key file is named from the root. */
	*field = "key_file";
	if (entry->key_file[0] != '\0' && entry->key_file[0] != '/')
		return EINVAL;

	/* Nothing is wrong. */
	*field = "";

	/* Succeeded. */
	return 0;
}

/* Tells whether a text is valid UTF-8 without a control character (U+0000 to U+001F, U+007F). */
static int
servers_text_fine(
	const char *text)
{
	const unsigned char *at;
	unsigned char lead;
	unsigned char lowest;
	unsigned char highest;
	unsigned more;
	unsigned index;

	/* One character at a time. */
	at = (const unsigned char *)text;
	while (*at != 0U) {
		lead = *at;

		/* A byte of ASCII, which must not be a control character. */
		if (lead < 0x80U) {
			if (lead < 0x20U || lead == 0x7fU)
				return 0;
			at++;
			continue;
		}

		/* The lead byte says how many bytes follow and what the first may be. */
		more = servers_continuations(lead, &lowest, &highest);
		if (more == 0U)
			return 0;

		/* The first continuation byte has its own range. */
		if (at[1] < lowest || at[1] > highest)
			return 0;

		/* The others are any continuation byte. */
		for (index = 2U; index <= more; index++) {
			if (at[index] < 0x80U || at[index] > 0xbfU)
				return 0;
		}

		at += more + 1U;
	}

	/* The whole text is fine. */
	return 1;
}

/* Gives the number of continuation bytes of a lead byte and the range of the first one; 0: not a lead byte. */
static unsigned
servers_continuations(
	unsigned char lead,
	unsigned char *lowest,
	unsigned char *highest)
{
	/* The usual range of a continuation byte. */
	*lowest = 0x80U;
	*highest = 0xbfU;

	/* A character of two bytes. */
	if (lead >= 0xc2U && lead <= 0xdfU)
		return 1U;

	/* A character of three bytes, without overlong forms and surrogates. */
	if (lead >= 0xe0U && lead <= 0xefU) {
		if (lead == 0xe0U)
			*lowest = 0xa0U;
		if (lead == 0xedU)
			*highest = 0x9fU;
		return 2U;
	}

	/* A character of four bytes, up to U+10FFFF. */
	if (lead >= 0xf0U && lead <= 0xf4U) {
		if (lead == 0xf0U)
			*lowest = 0x90U;
		if (lead == 0xf4U)
			*highest = 0x8fU;
		return 3U;
	}

	/* No character begins with this byte. */
	return 0U;
}

/* Tells whether a registration other than except has the name, ignoring the case of ASCII letters. */
static int
servers_name_taken(
	const struct rf_servers *servers,
	const char *name,
	const struct rf_registration *except)
{
	const struct rf_registration *other;
	size_t index;
	int match;

	/* Looks at each registration. */
	for (index = 0; index < servers->count; index++) {
		other = &servers->entries[index];
		if (other == except)
			continue;

		/* Two names that differ only in case would be hard to tell apart. */
		match = servers_names_match(other->name, name);
		if (match != 0)
			return 1;
	}

	/* The name is free. */
	return 0;
}

/* Compares two names, ignoring the case of ASCII letters. */
static int
servers_names_match(
	const char *left,
	const char *right)
{
	size_t index;
	char a;
	char b;

	/* One byte at a time, each in lower case. */
	for (index = 0;; index++) {
		a = left[index];
		if (a >= 'A' && a <= 'Z')
			a = (char)(a - 'A' + 'a');
		b = right[index];
		if (b >= 'A' && b <= 'Z')
			b = (char)(b - 'A' + 'a');
		if (a != b)
			return 0;

		/* Both ended together. */
		if (a == '\0')
			break;
	}

	/* The names match. */
	return 1;
}

/* Gives a server without a name its host (SFTP) or its share (SMB). */
static void
servers_usual_name(
	struct rf_registration *entry)
{
	const char *usual;
	size_t length;
	int smb;

	/* The share of SMB, when one is named; else the host. */
	usual = entry->place.host;
	smb = strcmp(entry->place.scheme, "smb");
	if (smb == 0 && entry->place.place[0] != '\0')
		usual = entry->place.place;

	/* A long one is cut between characters. */
	length = servers_cut(usual, SERVERS_NAME_MOST);
	memcpy(entry->name, usual, length);
	entry->name[length] = '\0';
}

/* Puts " 2" to " 99" after the name until one is free. */
static int
servers_number_name(
	const struct rf_servers *servers,
	struct rf_registration *entry,
	const struct rf_registration *except)
{
	char base[sizeof(entry->name)];
	char suffix[16];
	size_t suffix_length;
	size_t length;
	int number;
	int taken;

	/* Keeps the name the numbers are put after. */
	memcpy(base, entry->name, sizeof(base));

	/* Tries the numbers in their order. */
	for (number = 2; number <= SERVERS_NUMBER_MOST; number++) {
		(void)snprintf(suffix, sizeof(suffix), " %d", number);
		suffix_length = strlen(suffix);

		/* Cuts the name so that the number still fits. */
		length = servers_cut(base, SERVERS_NAME_MOST - suffix_length);
		memcpy(entry->name, base, length);
		memcpy(entry->name + length, suffix, suffix_length + 1U);

		/* The first free one is the name. */
		taken = servers_name_taken(servers, entry->name, except);
		if (taken == 0)
			break;
	}

	/* Every number is taken. */
	if (number > SERVERS_NUMBER_MOST) {
		memcpy(entry->name, base, sizeof(base));
		return EEXIST;
	}

	/* Succeeded: the name is free. */
	return 0;
}

/* Gives the length of the longest start of text, of at most most bytes, that ends between characters. */
static size_t
servers_cut(
	const char *text,
	size_t most)
{
	size_t length;

	/* A short text stays whole. */
	length = strlen(text);
	if (length <= most)
		return length;

	/* Steps back over the continuation bytes of a character that would be cut. */
	length = most;
	while (length > 0U && ((unsigned char)text[length] & 0xc0U) == 0x80U)
		length--;

	/* The text ends before that character. */
	return length;
}

/* Makes a random id that no registration has. */
static int
servers_new_id(
	const struct rf_servers *servers,
	char id[RF_SERVER_ID_SIZE])
{
	unsigned char bytes[8];
	size_t index;
	size_t other;
	int error;
	int same;

	/* Draws until an id is free. */
	for (;;) {
		error = getentropy(bytes, sizeof(bytes));
		if (error != 0)
			return errno;

		/* Writes it as 16 digits. */
		for (index = 0; index < sizeof(bytes); index++)
			(void)snprintf(id + index * 2U, 3U, "%02x", bytes[index]);

		/* Looks for the same one in the list. */
		same = 1;
		for (other = 0; other < servers->count; other++) {
			same = strcmp(servers->entries[other].id, id);
			if (same == 0)
				break;
		}

		if (same != 0)
			break;
	}

	/* Succeeded. */
	return 0;
}

/* Writes the list as the JSON text of the file. */
static int
servers_write(
	const struct rf_servers *servers,
	char **text,
	size_t *length)
{
	struct mj_value *root;
	struct mj_value *list;
	struct mj_value *object;
	size_t index;
	int error;

	/* The object with the version and the array. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = mj_number(root, "version", SERVERS_VERSION);
	if (error != 0) {
		mj_free(root);
		return error;
	}

	/* The array of the registrations. */
	list = mj_new(MJ_ARRAY);
	if (list == NULL) {
		mj_free(root);
		return ENOMEM;
	}

	/* The object owns the array from now on. */
	error = mj_attach(root, "servers", list);
	if (error != 0) {
		mj_free(list);
		mj_free(root);
		return error;
	}

	/* One object for each registration. */
	for (index = 0; index < servers->count; index++) {
		object = mj_new(MJ_OBJECT);
		if (object == NULL) {
			mj_free(root);
			return ENOMEM;
		}

		/* The array owns it, so the root frees it. */
		mj_append(list, object);
		error = rf_registration_to_json(&servers->entries[index], object);
		if (error != 0) {
			mj_free(root);
			return error;
		}
	}

	/* Writes the tree as text. */
	error = ol_json_write(root, text, length);
	mj_free(root);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Makes each missing directory above the file, private to the user. */
static int
servers_make_folders(
	const char *path)
{
	char folder[PATH_MAX];
	size_t length;
	size_t index;
	int error;

	/* Works on a copy that can be cut at each "/". */
	length = strlen(path);
	if (length >= sizeof(folder))
		return ENAMETOOLONG;
	memcpy(folder, path, length + 1U);

	/* Makes every directory from the top to the one of the file. */
	for (index = 1U; index < length; index++) {
		if (folder[index] != '/')
			continue;
		folder[index] = '\0';
		error = mkdir(folder, 0700);
		if (error != 0 && errno != EEXIST)
			return errno;
		folder[index] = '/';
	}

	/* Succeeded. */
	return 0;
}

/* Writes the text to a new file beside path and renames it over path. */
static int
servers_replace_file(
	const char *path,
	const char *text,
	size_t length)
{
	char temporary[PATH_MAX];
	const char *slash;
	const char *base;
	unsigned char random[8];
	int folder_length;
	int written;
	int descriptor;
	int error;

	/* The new file is hidden and has a name no other has. */
	error = getentropy(random, sizeof(random));
	if (error != 0)
		return errno;
	slash = strrchr(path, '/');
	base = path;
	folder_length = 0;
	if (slash != NULL) {
		base = slash + 1;
		folder_length = (int)(slash + 1 - path);
	}

	written = snprintf(temporary, sizeof(temporary), "%.*s.%s.%02x%02x%02x%02x%02x%02x%02x%02x", folder_length, path, base,
			   random[0], random[1], random[2], random[3], random[4], random[5], random[6], random[7]);
	if (written < 0 || (size_t)written >= sizeof(temporary))
		return ENAMETOOLONG;

	/* Makes the new file, for the user alone. */
	descriptor = open(temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (descriptor < 0)
		return errno;

	/* Writes it and makes it last before it takes the place of the old one. */
	error = servers_write_all(descriptor, text, length);
	if (error == 0) {
		written = fsync(descriptor);
		if (written != 0)
			error = errno;
	}

	/* Closes it, keeping the first failure. */
	written = close(descriptor);
	if (written != 0 && error == 0)
		error = errno;

	/* Puts it in place. */
	if (error == 0) {
		written = rename(temporary, path);
		if (written != 0)
			error = errno;
	}

	/* A file that did not take its place is not left behind. */
	if (error != 0) {
		(void)unlink(temporary);
		return error;
	}

	/* Makes the new name last too. */
	error = servers_sync_folder(path);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Writes all of the text. */
static int
servers_write_all(
	int descriptor,
	const char *text,
	size_t length)
{
	size_t used;
	ssize_t count;

	/* A write may take part of it. */
	used = 0U;
	while (used < length) {
		count = write(descriptor, text + used, length - used);
		if (count < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}

		used += (size_t)count;
	}

	/* Succeeded. */
	return 0;
}

/* Flushes the directory that holds path. */
static int
servers_sync_folder(
	const char *path)
{
	char folder[PATH_MAX];
	const char *slash;
	size_t length;
	int descriptor;
	int status;
	int error;

	/* The directory is what comes before the last "/", or the current one. */
	slash = strrchr(path, '/');
	if (slash == NULL) {
		memcpy(folder, ".", 2U);
	} else {
		length = (size_t)(slash - path);
		if (length == 0U)
			length = 1U;
		if (length >= sizeof(folder))
			return ENAMETOOLONG;
		memcpy(folder, path, length);
		folder[length] = '\0';
	}

	/* Opens it to flush it. */
	descriptor = open(folder, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (descriptor < 0)
		return errno;
	error = 0;
	status = fsync(descriptor);
	if (status != 0)
		error = errno;
	(void)close(descriptor);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Takes a text field, leaving it "" when it is not there. */
static int
servers_get_text(
	struct mj_value *object,
	const char *key,
	char *out,
	size_t size)
{
	const struct mj_value *value;
	size_t length;

	/* A field that is not there keeps its usual value. */
	value = mj_get(object, key);
	if (value == NULL)
		return 0;

	/* A field of another type is not this field. */
	if (value->type != MJ_STRING)
		return EINVAL;

	/* A text that does not fit is not cut. */
	length = strlen(value->text);
	if (length >= size)
		return ENAMETOOLONG;
	memcpy(out, value->text, length + 1U);

	/* Succeeded. */
	return 0;
}

/* Takes a true or false field, leaving the flag as it is when it is not there. */
static int
servers_get_flag(
	struct mj_value *object,
	const char *key,
	int *flag)
{
	int value;
	int error;

	/* Reads the literal. */
	value = 0;
	error = ol_json_boolean(object, key, &value);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return EINVAL;
	*flag = value;

	/* Succeeded. */
	return 0;
}
