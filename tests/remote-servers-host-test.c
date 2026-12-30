/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests of the list of servers of Remote Files (servers.h) and of the
 * words between the parent and a child (wire.h).  The wire's source is
 * included here so that the test can look at its buffers.
 *
 * Run through tests/remote-servers-host-test.sh with a directory to work in.
 */

#include "userland/desktop/remotefiles/servers.h"
#include "userland/desktop/remotefiles/wire.c"

#include "userland/desktop/libonline/json.h"

#include <signal.h>
#include <sys/stat.h>

/* The failures so far; the exit status of the program. */
static int failures;

/* The list the tests work on; it is large, so it is not on a stack. */
static struct rf_servers list;
static struct rf_servers again;

static void expect(const char *what, int good);
static void expect_number(const char *what, long long got, long long want);
static void expect_text(const char *what, const char *got, const char *want);
static void fill(struct rf_registration *entry, const char *scheme, const char *host, const char *name);
static void write_file(const char *path, const char *text);
static size_t read_file(const char *path, char *bytes, size_t size);
static int holds(const void *bytes, size_t length, const char *needle);
static void test_round_trip(const char *directory);
static void test_broken(const char *directory);
static void test_names(void);
static void test_rules(void);
static void test_labels(void);
static void test_json(void);
static void pair(int descriptors[2]);
static size_t encode(unsigned op, const struct mj_value *body, unsigned char *bytes, size_t size);
static struct mj_value *text_body(const char *key, const char *value);
static void test_wire_pieces(void);
static void test_wire_sizes(void);
static void test_wire_broken(void);
static void test_wire_secret(void);
static void test_wire_full(void);

int
main(
	int argc,
	char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: %s directory\n", argv[0]);
		return 2;
	}

	signal(SIGPIPE, SIG_IGN);
	test_round_trip(argv[1]);
	test_broken(argv[1]);
	test_names();
	test_rules();
	test_labels();
	test_json();
	test_wire_pieces();
	test_wire_sizes();
	test_wire_broken();
	test_wire_secret();
	test_wire_full();
	if (failures != 0) {
		fprintf(stderr, "%d checks failed\n", failures);
		return 1;
	}

	return 0;
}

static void
expect(
	const char *what,
	int good)
{
	if (good != 0)
		return;
	fprintf(stderr, "FAIL: %s\n", what);
	failures++;
}

static void
expect_number(
	const char *what,
	long long got,
	long long want)
{
	if (got == want)
		return;
	fprintf(stderr, "FAIL: %s: %lld, not %lld\n", what, got, want);
	failures++;
}

static void
expect_text(
	const char *what,
	const char *got,
	const char *want)
{
	if (strcmp(got, want) == 0)
		return;
	fprintf(stderr, "FAIL: %s: \"%s\", not \"%s\"\n", what, got, want);
	failures++;
}

/* A registration with the usual choices. */
static void
fill(
	struct rf_registration *entry,
	const char *scheme,
	const char *host,
	const char *name)
{
	memset(entry, 0, sizeof(*entry));
	snprintf(entry->place.scheme, sizeof(entry->place.scheme), "%s", scheme);
	snprintf(entry->place.host, sizeof(entry->place.host), "%s", host);
	snprintf(entry->name, sizeof(entry->name), "%s", name);
	entry->automatic = 1;
	entry->remember = 1;
}

static void
write_file(
	const char *path,
	const char *text)
{
	FILE *file;

	file = fopen(path, "wb");
	expect("open for writing", file != NULL);
	if (file == NULL)
		return;
	fputs(text, file);
	fclose(file);
}

static size_t
read_file(
	const char *path,
	char *bytes,
	size_t size)
{
	FILE *file;
	size_t length;

	file = fopen(path, "rb");
	if (file == NULL)
		return 0;
	length = fread(bytes, 1, size, file);
	fclose(file);
	return length;
}

static int
holds(
	const void *bytes,
	size_t length,
	const char *needle)
{
	return memmem(bytes, length, needle, strlen(needle)) != NULL;
}

/* Every field written and read again is the same. */
static void
test_round_trip(
	const char *directory)
{
	struct rf_registration entry;
	struct stat status;
	const char *field;
	char path[1024];
	int error;
	size_t index;

	/* The directory of the file does not exist yet. */
	snprintf(path, sizeof(path), "%s/home/.config/keiland/remote-servers.json", directory);

	/* A missing file is an empty list. */
	error = rf_servers_load(path, &list);
	expect_number("a missing file", error, 0);
	expect_number("empty", (long long)list.count, 0);
	expect_number("not broken", list.broken, 0);

	/* SFTP with every field it may have. */
	fill(&entry, "sftp", "nas.example", "写真 \"old\"");
	entry.place.port = 2222;
	snprintf(entry.place.user, sizeof(entry.place.user), "%s", "sam \\ \"x\"");
	snprintf(entry.place.folder, sizeof(entry.place.folder), "%s", "/data/日本");
	snprintf(entry.key_file, sizeof(entry.key_file), "%s", "/home/user/.ssh/id_ed25519");
	entry.automatic = 0;
	entry.remember = 0;
	error = rf_servers_put(&list, &entry, &field);
	expect_number("put sftp", error, 0);
	expect_number("an id of 16", (long long)strlen(entry.id), 16);

	/* SMB with its own fields. */
	fill(&entry, "smb", "server", "");
	snprintf(entry.place.domain, sizeof(entry.place.domain), "%s", "WORK");
	snprintf(entry.place.user, sizeof(entry.place.user), "%s", "bob");
	snprintf(entry.place.place, sizeof(entry.place.place), "%s", "share");
	entry.guest = 1;
	error = rf_servers_put(&list, &entry, &field);
	expect_number("put smb", error, 0);
	expect_text("a share names it", entry.name, "share");

	error = rf_servers_save(path, &list);
	expect_number("save", error, 0);
	error = stat(path, &status);
	expect("stat", error == 0);
	expect_number("mode 0600", status.st_mode & 0777, 0600);

	error = rf_servers_load(path, &again);
	expect_number("load", error, 0);
	expect_number("two", (long long)again.count, 2);
	for (index = 0; index < 2U; index++) {
		expect("the same entry", memcmp(&again.entries[index], &list.entries[index], sizeof(list.entries[index])) == 0);
	}

	/* Saving over it works and leaves no file beside it. */
	error = rf_servers_save(path, &again);
	expect_number("save again", error, 0);

	/* An unknown field is passed over. */
	write_file(path, "{\"version\":1,\"later\":{},\"servers\":[{\"id\":\"0123456789abcdef\",\"name\":\"n\",\"scheme\":\"sftp\",\"host\":\"h\",\"new\":[1]}]}");
	error = rf_servers_load(path, &again);
	expect_number("unknown fields", error, 0);
	expect_number("one", (long long)again.count, 1);
	expect_number("automatic is on", again.entries[0].automatic, 1);
	expect_number("remember is on", again.entries[0].remember, 1);
	expect_number("guest is off", again.entries[0].guest, 0);
}

/* A file that cannot be read leaves the list broken and is not touched. */
static void
test_broken(
	const char *directory)
{
	static char many[16384];
	static char before[16384];
	static char after[16384];
	const char *cases[9];
	struct rf_registration entry;
	char path[1024];
	size_t length;
	size_t before_length;
	size_t after_length;
	size_t index;
	size_t at;
	int error;

	cases[0] = "";
	cases[1] = "{\"version\":1,\"servers\":[";
	cases[2] = "{\"version\":2,\"servers\":[]}";
	cases[3] = "{\"servers\":[]}";
	cases[4] = "{\"version\":1,\"servers\":{}}";
	cases[5] = "{\"version\":1,\"servers\":[{\"id\":\"0123\",\"name\":\"n\",\"scheme\":\"sftp\",\"host\":\"h\"}]}";
	cases[6] = "{\"version\":1,\"servers\":[{\"id\":\"0123456789abcdef\",\"name\":\"n\",\"scheme\":\"sftp\",\"host\":\"\"}]}";
	cases[7] = "{\"version\":1,\"servers\":[{\"id\":\"0123456789abcdef\",\"name\":\"n\",\"scheme\":\"sftp\",\"host\":\"h\"},"
		"{\"id\":\"0123456789abcdee\",\"name\":\"N\",\"scheme\":\"sftp\",\"host\":\"g\"}]}";

	/* The ninth holds one server too many. */
	at = (size_t)snprintf(many, sizeof(many), "{\"version\":1,\"servers\":[");
	for (index = 0; index < 33U; index++) {
		at += (size_t)snprintf(many + at, sizeof(many) - at,
				       "%s{\"id\":\"00000000000000%02zx\",\"name\":\"n%zu\",\"scheme\":\"sftp\",\"host\":\"h\"}",
				       index == 0 ? "" : ",", index, index);
	}
	snprintf(many + at, sizeof(many) - at, "]}");
	cases[8] = many;

	snprintf(path, sizeof(path), "%s/broken.json", directory);
	for (index = 0; index < 9U; index++) {
		write_file(path, cases[index]);
		before_length = read_file(path, before, sizeof(before));
		error = rf_servers_load(path, &list);
		if (error == 0)
			fprintf(stderr, "case %zu loaded\n", index);
		expect("an error", error != 0);
		expect_number("broken", list.broken, 1);
		expect_number("nothing", (long long)list.count, 0);
		error = rf_servers_save(path, &list);
		expect_number("no writing", error, EIO);
		fill(&entry, "sftp", "h", "x");
		error = rf_servers_put(&list, &entry, NULL);
		expect_number("no adding", error, EIO);
		error = rf_servers_remove(&list, "0123456789abcdef");
		expect_number("no removing", error, EIO);
		after_length = read_file(path, after, sizeof(after));
		length = before_length;
		expect("unchanged", after_length == length && memcmp(before, after, length) == 0);
	}

	/* A directory in place of the file is broken too. */
	snprintf(path, sizeof(path), "%s/folder.json", directory);
	mkdir(path, 0700);
	error = rf_servers_load(path, &list);
	expect("a directory", error != 0 && list.broken == 1);
}

/* Usual names, numbers, the limit of the list. */
static void
test_names(
	void)
{
	struct rf_registration entry;
	const char *field;
	char name[512];
	char id[RF_SERVER_ID_SIZE];
	int error;
	int index;
	size_t length;

	memset(&list, 0, sizeof(list));

	/* The host of SFTP names it, and the next ones take numbers. */
	for (index = 1; index <= 32; index++) {
		fill(&entry, "sftp", "nas", "");
		error = rf_servers_put(&list, &entry, &field);
		expect_number("put a usual one", error, 0);
		if (index == 1)
			snprintf(name, sizeof(name), "nas");
		else
			snprintf(name, sizeof(name), "nas %d", index);
		expect_text("a numbered name", entry.name, name);
	}

	/* The 33rd does not fit. */
	fill(&entry, "sftp", "other", "");
	error = rf_servers_put(&list, &entry, &field);
	expect_number("the 33rd", error, ENOSPC);
	expect_number("32 stay", (long long)list.count, 32);

	/* A replacement keeps its place and its own name is free for it. */
	entry = list.entries[4];
	snprintf(entry.place.user, sizeof(entry.place.user), "u");
	error = rf_servers_put(&list, &entry, &field);
	expect_number("replace", error, 0);
	expect_text("replaced", list.entries[4].place.user, "u");

	/* Another's name, in any case, is refused to a replacement. */
	snprintf(entry.name, sizeof(entry.name), "NAS 7");
	error = rf_servers_put(&list, &entry, &field);
	expect_number("a taken name", error, EEXIST);
	expect_text("the field", field, "name");

	/* An id that is not there. */
	memcpy(entry.id, "ffffffffffffffff", sizeof(entry.id));
	error = rf_servers_put(&list, &entry, &field);
	expect_number("unknown id", error, ENOENT);

	/* Removing keeps the order. */
	memcpy(id, list.entries[0].id, sizeof(id));
	error = rf_servers_remove(&list, id);
	expect_number("remove", error, 0);
	expect_text("the next is first", list.entries[0].name, "nas 2");
	error = rf_servers_remove(&list, id);
	expect_number("twice", error, ENOENT);
	expect("not found", rf_servers_find(&list, id) == NULL);

	/* A name the user wrote is not numbered. */
	fill(&entry, "sftp", "nas", "nas 3");
	error = rf_servers_put(&list, &entry, &field);
	expect_number("a written name that is taken", error, EEXIST);

	/* A long host is cut between characters at 240 bytes. */
	memset(&list, 0, sizeof(list));
	fill(&entry, "sftp", "h", "");
	length = 0;
	while (length + 3U < sizeof(entry.place.host) - 1U) {
		memcpy(entry.place.host + length, "あ", 3);
		length += 3U;
	}
	entry.place.host[length] = '\0';
	error = rf_servers_put(&list, &entry, &field);
	expect_number("a long usual name", error, 0);
	expect_number("cut at 240", (long long)strlen(entry.name), 240);
	fill(&entry, "sftp", "h", "");
	snprintf(entry.place.host, sizeof(entry.place.host), "%s", list.entries[0].place.host);
	error = rf_servers_put(&list, &entry, &field);
	expect_number("a long numbered name", error, 0);
	expect_number("cut before the number", (long long)strlen(entry.name), 239);
}

/* Each rule names the field that breaks it. */
static void
test_rules(
	void)
{
	struct rf_registration entry;
	const char *field;
	int error;

	memset(&list, 0, sizeof(list));
	fill(&entry, "ftp", "h", "n");
	error = rf_servers_put(&list, &entry, &field);
	expect_number("ftp", error, EINVAL);
	expect_text("field of ftp", field, "scheme");

	fill(&entry, "sftp", "", "n");
	error = rf_servers_put(&list, &entry, &field);
	expect_number("no host", error, EINVAL);
	expect_text("field of host", field, "host");

	fill(&entry, "sftp", "a\nb", "n");
	error = rf_servers_put(&list, &entry, &field);
	expect_number("a newline", error, EINVAL);
	expect_text("field of newline", field, "host");

	fill(&entry, "sftp", "h", "n");
	memcpy(entry.place.user, "\xed\xa0\x80", 4);
	error = rf_servers_put(&list, &entry, &field);
	expect_number("a surrogate", error, EINVAL);
	expect_text("field of surrogate", field, "user");

	fill(&entry, "sftp", "h", "n");
	memcpy(entry.place.folder, "a\xff", 3);
	error = rf_servers_put(&list, &entry, &field);
	expect_number("a stray byte", error, EINVAL);
	expect_text("field of stray byte", field, "folder");

	fill(&entry, "sftp", "h", ".hidden");
	error = rf_servers_put(&list, &entry, &field);
	expect_number("hidden", error, EINVAL);
	expect_text("field of hidden", field, "name");

	fill(&entry, "sftp", "h", "a/b");
	error = rf_servers_put(&list, &entry, &field);
	expect_number("a slash", error, EINVAL);

	fill(&entry, "sftp", "h", "n");
	snprintf(entry.place.place, sizeof(entry.place.place), "s");
	error = rf_servers_put(&list, &entry, &field);
	expect_number("sftp with a share", error, EINVAL);
	expect_text("field of share", field, "place");

	fill(&entry, "sftp", "h", "n");
	entry.guest = 1;
	error = rf_servers_put(&list, &entry, &field);
	expect_number("sftp guest", error, EINVAL);
	expect_text("field of guest", field, "guest");

	fill(&entry, "sftp", "h", "n");
	snprintf(entry.key_file, sizeof(entry.key_file), "keys/id");
	error = rf_servers_put(&list, &entry, &field);
	expect_number("a relative key file", error, EINVAL);
	expect_text("field of key file", field, "key_file");

	expect_number("nothing was added", (long long)list.count, 0);
}

/* The labels of the secrets do not depend on the registration. */
static void
test_labels(
	void)
{
	struct rf_registration first;
	struct rf_registration second;
	char one[700];
	char two[700];
	char long_subject[700];
	int error;

	fill(&first, "sftp", "nas", "one");
	snprintf(first.place.user, sizeof(first.place.user), "sam");
	fill(&second, "sftp", "nas", "two");
	snprintf(second.place.user, sizeof(second.place.user), "sam");
	second.place.port = 22;
	snprintf(second.place.folder, sizeof(second.place.folder), "/x");
	error = rf_registration_label(&first, RF_ASK_PASSWORD, "sam@nas", one, sizeof(one));
	expect_number("label", error, 0);
	expect_text("sftp", one, "remotefiles sftp://sam@nas:22");
	error = rf_registration_label(&second, RF_ASK_PASSWORD, "someone@else", two, sizeof(two));
	expect_number("label 2", error, 0);
	expect_text("the same", two, one);

	first.place.user[0] = '\0';
	first.place.port = 2022;
	error = rf_registration_label(&first, RF_ASK_PASSWORD, "bob@nas", one, sizeof(one));
	expect_text("the subject's user", one, "remotefiles sftp://bob@nas:2022");

	fill(&first, "smb", "server", "s");
	snprintf(first.place.domain, sizeof(first.place.domain), "WORK");
	snprintf(first.place.user, sizeof(first.place.user), "carol");
	error = rf_registration_label(&first, RF_ASK_PASSWORD, "carol@server", one, sizeof(one));
	expect_text("smb", one, "remotefiles smb://WORK;carol@server");

	error = rf_registration_label(&first, RF_ASK_PASSPHRASE, "/home/user/.ssh/id_ed25519", one, sizeof(one));
	expect_text("a key", one, "remotefiles key /home/user/.ssh/id_ed25519");

	error = rf_registration_label(&first, RF_ASK_NEW_KEY, "server", one, sizeof(one));
	expect_number("a new key has no secret", error, EINVAL);

	memset(long_subject, 'k', sizeof(long_subject) - 1U);
	long_subject[sizeof(long_subject) - 1U] = '\0';
	error = rf_registration_label(&first, RF_ASK_PASSPHRASE, long_subject, one, sizeof(one));
	expect_number("too long", error, ENAMETOOLONG);
	error = rf_registration_label(&first, RF_ASK_PASSWORD, "a@b", one, 10);
	expect_number("too small", error, ENAMETOOLONG);
}

/* Wrong types and long texts are refused. */
static void
test_json(
	void)
{
	static const char *texts[4] = {
		"{\"host\":1}",
		"{\"port\":70000}",
		"{\"port\":\"x\"}",
		"{\"automatic\":\"yes\"}"
	};
	struct rf_registration entry;
	struct mj_value *value;
	char big[400];
	int error;
	size_t index;

	for (index = 0; index < 4U; index++) {
		value = NULL;
		error = ol_json_parse(texts[index], strlen(texts[index]), &value);
		expect_number("parse", error, 0);
		error = rf_registration_from_json(value, &entry);
		expect_number("wrong type", error, EINVAL);
		mj_free(value);
	}

	memset(big, 'h', sizeof(big) - 1U);
	big[sizeof(big) - 1U] = '\0';
	value = text_body("host", big);
	error = rf_registration_from_json(value, &entry);
	expect_number("too long", error, ENAMETOOLONG);
	mj_free(value);
	error = rf_registration_from_json(NULL, &entry);
	expect_number("no object", error, EINVAL);
}

static void
pair(
	int descriptors[2])
{
	int status;

	status = socketpair(AF_UNIX, SOCK_STREAM, 0, descriptors);
	expect("socketpair", status == 0);
}

/* The bytes of one message, read from the other end by hand. */
static size_t
encode(
	unsigned op,
	const struct mj_value *body,
	unsigned char *bytes,
	size_t size)
{
	struct rf_wire *wire;
	int descriptors[2];
	size_t length;
	ssize_t count;
	int error;

	pair(descriptors);
	error = rf_wire_open(descriptors[0], &wire);
	expect_number("open", error, 0);
	error = rf_wire_send(wire, op, body, 0);
	expect_number("send", error, 0);
	error = rf_wire_step(wire, 0);
	expect_number("flush", error, 0);
	fcntl(descriptors[1], F_SETFL, O_NONBLOCK);
	length = 0;
	for (;;) {
		count = recv(descriptors[1], bytes + length, size - length, 0);
		if (count <= 0)
			break;
		length += (size_t)count;
	}
	rf_wire_close(wire);
	close(descriptors[1]);
	return length;
}

static struct mj_value *
text_body(
	const char *key,
	const char *value)
{
	struct mj_value *body;

	body = mj_new(MJ_OBJECT);
	ol_json_set_text(body, key, value);
	return body;
}

/* A message that comes one byte at a time is taken when it is whole. */
static void
test_wire_pieces(
	void)
{
	static unsigned char bytes[4096];
	struct rf_wire *wire;
	struct mj_value *body;
	int descriptors[2];
	size_t length;
	size_t index;
	size_t got;
	unsigned op;
	char *json;
	int error;
	int taken;

	body = text_body("detail", "引用 \"x\"");
	length = encode(RF_WIRE_STATE, body, bytes, sizeof(bytes));
	mj_free(body);
	expect("a header and text", length > 16);

	pair(descriptors);
	error = rf_wire_open(descriptors[0], &wire);
	expect_number("open", error, 0);
	expect_number("wants to read", rf_wire_wants(wire), POLLIN);
	for (index = 0; index < length; index++) {
		expect("one byte", write(descriptors[1], bytes + index, 1) == 1);
		error = rf_wire_step(wire, POLLIN);
		expect_number("step", error, 0);
		taken = rf_wire_take(wire, &op, &json, &got);
		expect_number("only when whole", taken, index == length - 1U);
	}
	expect_number("the operation", op, RF_WIRE_STATE);
	expect_number("the length", (long long)got, (long long)length - 16);
	expect("the text", strstr(json, "引用 \\\"x\\\"") != NULL);
	free(json);

	/* Two at once, then the close: both are taken and the end is told. */
	expect("twice", write(descriptors[1], bytes, length) == (ssize_t)length);
	expect("twice", write(descriptors[1], bytes, length) == (ssize_t)length);
	close(descriptors[1]);
	error = rf_wire_step(wire, POLLIN | POLLHUP);
	expect_number("closed", error, EPIPE);
	expect_number("first", rf_wire_take(wire, &op, &json, &got), 1);
	free(json);
	expect_number("second", rf_wire_take(wire, &op, &json, &got), 1);
	free(json);
	expect_number("no third", rf_wire_take(wire, &op, &json, &got), 0);
	expect_number("stays closed", rf_wire_send(wire, RF_WIRE_RETRY, NULL, 0), EPIPE);
	rf_wire_close(wire);

	/* A cut in the middle of a message. */
	pair(descriptors);
	rf_wire_open(descriptors[0], &wire);
	expect("half", write(descriptors[1], bytes, length / 2U) == (ssize_t)(length / 2U));
	close(descriptors[1]);
	error = rf_wire_step(wire, POLLIN | POLLHUP);
	expect_number("cut", error, EPIPE);
	expect_number("nothing to take", rf_wire_take(wire, &op, &json, &got), 0);
	rf_wire_close(wire);

	/* A body of NULL is an empty object. */
	length = encode(RF_WIRE_RETRY, NULL, bytes, sizeof(bytes));
	expect_number("empty object", (long long)length, 18);
	expect("braces", memcmp(bytes + 16, "{}", 2) == 0);
}

/* The largest text goes through; one more byte is refused. */
static void
test_wire_sizes(
	void)
{
	static unsigned char bytes[128U * 1024U];
	static char text[70000];
	struct rf_wire *from;
	struct rf_wire *to;
	struct mj_value *body;
	int descriptors[2];
	size_t overhead;
	size_t got;
	unsigned op;
	char *json;
	int error;
	int round;

	/* The bytes around the value, measured with an empty one. */
	body = text_body("d", "");
	overhead = encode(RF_WIRE_STATE, body, bytes, sizeof(bytes)) - 16U;
	mj_free(body);

	memset(text, 'a', RF_WIRE_PAYLOAD_MOST - overhead);
	text[RF_WIRE_PAYLOAD_MOST - overhead] = '\0';
	body = text_body("d", text);
	pair(descriptors);
	rf_wire_open(descriptors[0], &from);
	rf_wire_open(descriptors[1], &to);
	error = rf_wire_send(from, RF_WIRE_STATE, body, 0);
	expect_number("the largest", error, 0);
	mj_free(body);
	got = 0;
	for (round = 0; round < 100000 && got == 0; round++) {
		rf_wire_step(from, 0);
		rf_wire_step(to, POLLIN);
		if (rf_wire_take(to, &op, &json, &got) != 0) {
			expect_number("its length", (long long)got, RF_WIRE_PAYLOAD_MOST);
			free(json);
		}
	}
	expect("it came", got != 0);

	text[RF_WIRE_PAYLOAD_MOST - overhead] = 'a';
	text[RF_WIRE_PAYLOAD_MOST - overhead + 1U] = '\0';
	body = text_body("d", text);
	error = rf_wire_send(from, RF_WIRE_STATE, body, 0);
	expect_number("one more", error, EMSGSIZE);
	mj_free(body);
	memset(text, 'a', sizeof(text) - 1U);
	text[sizeof(text) - 1U] = '\0';
	body = text_body("d", text);
	error = rf_wire_send(from, RF_WIRE_STATE, body, 0);
	expect_number("far more", error, EMSGSIZE);
	mj_free(body);
	rf_wire_close(from);
	rf_wire_close(to);
}

/* A length past the limit, a wrong magic and a wrong version break the wire. */
static void
test_wire_broken(
	void)
{
	static unsigned char good[64];
	unsigned char bad[64];
	struct rf_wire *wire;
	int descriptors[2];
	size_t length;
	size_t got;
	unsigned op;
	char *json;
	int which;
	int error;

	length = encode(RF_WIRE_RETRY, NULL, good, sizeof(good));
	for (which = 0; which < 3; which++) {
		memcpy(bad, good, length);
		if (which == 0) {
			bad[8] = 1;
			bad[10] = 1;	/* 65537 */
		}
		if (which == 1)
			bad[0] ^= 1;
		if (which == 2)
			bad[4] = 2;
		pair(descriptors);
		rf_wire_open(descriptors[0], &wire);
		expect("a good one first", write(descriptors[1], good, length) == (ssize_t)length);
		expect("then a bad one", write(descriptors[1], bad, length) == (ssize_t)length);
		error = rf_wire_step(wire, POLLIN);
		expect_number("broken", error, EPROTO);
		expect_number("the good one is taken", rf_wire_take(wire, &op, &json, &got), 1);
		free(json);
		expect_number("not the bad one", rf_wire_take(wire, &op, &json, &got), 0);
		rf_wire_close(wire);
		close(descriptors[1]);
	}
}

/* Nothing of a password stays in the buffers once it was sent and taken. */
static void
test_wire_secret(
	void)
{
	static const char *secret = "s3cret-Pa55word";
	struct rf_wire *from;
	struct rf_wire *to;
	struct mj_value *body;
	int descriptors[2];
	size_t got;
	unsigned op;
	char *json;
	int error;

	pair(descriptors);
	rf_wire_open(descriptors[0], &from);
	rf_wire_open(descriptors[1], &to);
	body = text_body("secret", secret);
	error = rf_wire_send(from, RF_WIRE_ANSWER, body, 1);
	expect_number("send", error, 0);
	mj_free(body);
	expect("waits in out", holds(from->out, from->out_size, secret));
	expect("not in the text room", !holds(from->text, WIRE_TEXT_SIZE, secret));
	error = rf_wire_step(from, 0);
	expect_number("flush", error, 0);
	expect("gone from out", !holds(from->out, from->out_size, secret));
	expect_number("wants only to read", rf_wire_wants(from), POLLIN);

	error = rf_wire_step(to, POLLIN);
	expect_number("receive", error, 0);
	expect("in the input", holds(to->in, WIRE_IN_SIZE, secret));
	expect_number("take", rf_wire_take(to, &op, &json, &got), 1);
	expect("the taken copy", strstr(json, secret) != NULL);
	explicit_bzero(json, got);
	free(json);
	expect("gone from the input", !holds(to->in, WIRE_IN_SIZE, secret));
	rf_wire_close(from);
	rf_wire_close(to);
}

/* A reader that does not read makes the send fail, and then gets it all. */
static void
test_wire_full(
	void)
{
	static char text[32000];
	struct rf_wire *from;
	struct rf_wire *to;
	struct mj_value *body;
	int descriptors[2];
	size_t got;
	unsigned op;
	char *json;
	int sent;
	int taken;
	int error;
	int round;

	memset(text, 'b', sizeof(text) - 1U);
	text[sizeof(text) - 1U] = '\0';
	body = text_body("d", text);
	pair(descriptors);
	rf_wire_open(descriptors[0], &from);
	rf_wire_open(descriptors[1], &to);
	for (sent = 0; sent < 100; sent++) {
		error = rf_wire_send(from, RF_WIRE_STATE, body, 0);
		if (error != 0)
			break;
	}
	expect_number("it refuses", error, ENOBUFS);
	expect("after some", sent > 10);
	expect_number("wants to write", rf_wire_wants(from), POLLIN | POLLOUT);
	taken = 0;
	for (round = 0; round < 100000 && taken < sent; round++) {
		rf_wire_step(from, POLLOUT);
		rf_wire_step(to, POLLIN);
		while (rf_wire_take(to, &op, &json, &got) != 0) {
			free(json);
			taken++;
		}
	}
	expect_number("all came", taken, sent);
	mj_free(body);
	rf_wire_close(from);
	rf_wire_close(to);
}
