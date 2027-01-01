/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the NTLM users file of rdpd (userland/desktop/rdpd/main.c):
 * adding a user keeps every other line of the file, or leaves the file as it
 * was, and an entry gives its user's hash or nothing.  It also tests that the
 * socket of a connection closes on exec.  The file is in the output directory, and its opening and reading can
 * be made to fail.  The hash of a password is faked.
 *
 *   sh tests/rdpd-users-host-test.sh OUTDIR
 */

#include "userland/desktop/rdpd/rdpd.h"

#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

/* The server's state is in the output directory of the test. */
#undef RDPD_STATE_PARENT
#undef RDPD_NTLM_USERS_PATH
#define RDPD_STATE_PARENT	TEST_DIR "/state"
#define RDPD_NTLM_USERS_PATH	TEST_DIR "/state/rdpd/ntlm.users"

/* The file a password for "--add-user" is read from. */
#define PASSWORD_PATH		TEST_DIR "/password"

static FILE *users_open(const char *path, const char *mode);

/* The server opens its files through the test. */
#define fopen users_open
#define main rdpd_main
#include "userland/desktop/rdpd/main.c"
#undef main
#undef fopen

/* A line for alice, as "--add-user" writes it for the password "new". */
#define ALICE_NEW	"alice:ntlm:6e6577000000000000000000000000aa\n"

/* The number of checks and of those that failed. */
static unsigned checks;
static unsigned failures;

/* The error the next openings of the users file fail with, or 0. */
static int open_error;

/* How many bytes of the users file can be read before an error, or -1 for all. */
static long read_limit;

/* The bytes the failing stream has given so far. */
static long read_done;

/* How many passwords the fake account check has refused. */
static unsigned account_refusals;

static ssize_t limited_read(void *cookie, char *out, size_t size);
static int limited_close(void *cookie);
static void check(int ok, const char *test, const char *what);
static void put_file(const char *path, const char *text);
static int file_is(const char *text);
static int temporary_is_gone(void);
static int add_user(const char *name, const char *password);
static void test_add(void);
static void test_other_password(void);
static void test_empty_password(void);
static void test_password_length(void);
static void test_unreadable(void);
static void test_read_error(void);
static void test_long_lines(void);
static void test_long_lines_read(void);
static int signs_in(const char *name, const char *password);
static void test_entries(void);
static void test_accept(void);

/* The fake account check. */

/*
 * Takes "new" as the password of every account.
 */
int
rdpd_auth_user(
	const char *user,
	const char *password,
	uid_t *out_uid,
	gid_t *out_gid,
	char *out_home,
	size_t home_cap,
	char *out_shell,
	size_t shell_cap)
{
	int differs;

	(void)user;
	(void)out_uid;
	(void)out_gid;
	(void)out_home;
	(void)home_cap;
	(void)out_shell;
	(void)shell_cap;

	/* The one password. */
	differs = strcmp(password, "new");
	if (differs != 0) {
		account_refusals++;
		return EACCES;
	}

	/* Succeeded: the password is right. */
	return 0;
}

/* The fake library. */

/*
 * Makes a hash that shows the first bytes of the password it came from.
 */
void
rdp_ntlm_nt_hash(
	const char *password,
	uint8_t out[16])
{
	size_t length;

	/* The password, cut to 15 bytes, and a mark. */
	length = strlen(password);
	if (length > 15U)
		length = 15U;

	/* The rest is zero. */
	memset(out, 0, 16U);
	memcpy(out, password, length);
	out[15] = 0xaaU;
}

/*
 * Erases by writing zeros.
 */
void
OPENSSL_cleanse(
	void *ptr,
	size_t len)
{
	memset(ptr, 0, len);
}

/* Opens a file for the server, or fails as the test asked. */
static FILE *
users_open(
	const char *path,
	const char *mode)
{
	cookie_io_functions_t functions;
	FILE *file;
	FILE *limited;
	int differs;

	/* Only the users file can be made to fail. */
	differs = strcmp(path, RDPD_NTLM_USERS_PATH);
	if (differs == 0 && open_error != 0) {
		errno = open_error;
		return NULL;
	}

	/* The file itself. */
	file = fopen(path, mode);
	if (file == NULL || differs != 0 || read_limit < 0)
		return file;

	/* A stream over it whose reading fails part of the way. */
	read_done = 0;
	memset(&functions, 0, sizeof(functions));
	functions.read = limited_read;
	functions.close = limited_close;
	limited = fopencookie(file, mode, functions);
	if (limited == NULL)
		(void)fclose(file);

	/* Succeeded: the stream, or NULL when it could not be made. */
	return limited;
}

/* Reads up to the limit, and fails after it. */
static ssize_t
limited_read(
	void *cookie,
	char *out,
	size_t size)
{
	size_t got;

	/* Nothing is left before the error. */
	if (read_done >= read_limit) {
		errno = EIO;
		return -1;
	}

	/* What the limit allows. */
	if (size > (size_t)(read_limit - read_done))
		size = (size_t)(read_limit - read_done);

	/* Reads it from the file. */
	got = fread(out, 1U, size, (FILE *)cookie);
	read_done += (long)got;

	/* Succeeded: how much came. */
	return (ssize_t)got;
}

/* Closes the file under the failing stream. */
static int
limited_close(
	void *cookie)
{
	int closed;

	/* The file is the stream's own. */
	closed = fclose((FILE *)cookie);
	if (closed != 0)
		return -1;

	/* Succeeded. */
	return 0;
}

/* Records one check, and says so when it failed. */
static void
check(
	int ok,
	const char *test,
	const char *what)
{
	checks++;
	if (ok)
		return;

	/* A failed check is counted and named. */
	failures++;
	printf("FAIL %s: %s\n", test, what);
}

/* Makes a file hold the text. */
static void
put_file(
	const char *path,
	const char *text)
{
	FILE *file;
	int put;
	int closed;

	/* A file that cannot be made is a failed check. */
	file = fopen(path, "w");
	check(file != NULL, "setup", path);
	if (file == NULL)
		return;

	/* Writes the text. */
	put = fputs(text, file);
	closed = fclose(file);
	check(put != EOF && closed == 0, "setup", "write");
}

/* Tells whether the users file holds exactly the text. */
static int
file_is(
	const char *text)
{
	static char have[4096];
	FILE *file;
	size_t got;
	size_t want;
	int differs;

	/* Reads the whole file. */
	file = fopen(RDPD_NTLM_USERS_PATH, "r");
	if (file == NULL)
		return 0;

	/* The lines in the tests are shorter than the buffer. */
	got = fread(have, 1U, sizeof(have), file);
	(void)fclose(file);

	/* Another length is another text. */
	want = strlen(text);
	if (got != want)
		return 0;

	/* Compares the bytes. */
	differs = memcmp(have, text, want);
	if (differs != 0)
		return 0;

	/* Succeeded: the same text. */
	return 1;
}

/* Tells whether no unfinished new file was left beside the users file. */
static int
temporary_is_gone(void)
{
	int there;

	/* The name the server writes the new file under. */
	there = access(RDPD_NTLM_USERS_PATH ".tmp", F_OK);
	if (there == 0)
		return 0;

	/* Succeeded: nothing is there. */
	return 1;
}

/* Runs "rdpd --add-user" with the password as its standard input, and gives its exit status. */
static int
add_user(
	const char *name,
	const char *password)
{
	static char program[] = "rdpd";
	static char option[] = "--add-user";
	static char user[64];
	char *argv[4];
	FILE *input;
	int status;

	/* The input is the file's text. */
	put_file(PASSWORD_PATH, password);
	input = freopen(PASSWORD_PATH, "r", stdin);
	check(input != NULL, "setup", "standard input");

	/* The command line. */
	(void)snprintf(user, sizeof(user), "%s", name);
	argv[0] = program;
	argv[1] = option;
	argv[2] = user;
	argv[3] = NULL;
	status = rdpd_main(3, argv);

	/* Succeeded: the command ended with this status. */
	return status;
}

/* A new user is added to a new file and to an old one, and replaces only itself. */
static void
test_add(void)
{
	int status;
	int same;

	/* No file yet (one of an earlier run is moved away): the user is the only line. */
	(void)rename(RDPD_NTLM_USERS_PATH, TEST_DIR "/state/before");
	status = add_user("alice", "new\n");
	same = file_is(ALICE_NEW);
	check(status == 0 && same, "add", "the first user");

	/* The user's old line goes, and the others stay as they are. */
	put_file(RDPD_NTLM_USERS_PATH, "# note\nbob:secret\nalice:old\nalice2:x\n");
	status = add_user("alice", "new\n");
	same = file_is("# note\nbob:secret\nalice2:x\n" ALICE_NEW);
	check(status == 0 && same, "add", "replaced beside the others");

	/* A last line without a line ending does not run into the new one. */
	put_file(RDPD_NTLM_USERS_PATH, "bob:secret");
	status = add_user("alice", "new\n");
	same = file_is("bob:secret\n" ALICE_NEW);
	check(status == 0 && same, "add", "after a line without its ending");

	/* The user's own line without a line ending leaves nothing behind. */
	put_file(RDPD_NTLM_USERS_PATH, "bob:secret\nalice:old");
	status = add_user("alice", "new\n");
	same = file_is("bob:secret\n" ALICE_NEW);
	check(status == 0 && same, "add", "in place of a line without its ending");
}

/* A password that is not the account's is checked and saved all the same. */
static void
test_other_password(void)
{
	int status;
	int same;

	/* The account's password is not asked about again. */
	account_refusals = 0U;
	put_file(RDPD_NTLM_USERS_PATH, "");
	status = add_user("alice", "new\n");
	check(status == 0 && account_refusals == 0U, "other", "the account's password");

	/* Another one is noticed, and its entry takes the old one's place. */
	status = add_user("alice", "another\n");
	same = file_is(ALICE_NEW);
	check(status == 0 && account_refusals == 1U, "other", "another password is noticed");
	check(!same, "other", "another password is saved");
}

/* An empty password is refused, and the user's old entry stays. */
static void
test_empty_password(void)
{
	static const char *const inputs[] = { "", "\n", "\r\n", "\nnew\n" };
	size_t i;
	int status;
	int same;

	/* No input at all, and an empty first line. */
	for (i = 0U; i < sizeof(inputs) / sizeof(inputs[0]); i++) {
		put_file(RDPD_NTLM_USERS_PATH, "alice:old\nbob:secret\n");
		status = add_user("alice", inputs[i]);
		same = file_is("alice:old\nbob:secret\n");
		check(status == 1 && same, "empty password", "refused");
	}
}

/* A password up to 255 bytes is taken whole, and a longer one is refused, not cut. */
static void
test_password_length(void)
{
	static const char *const endings[] = { "", "\n", "\r\n", "\r\ry\n" };
	static char input[700];
	size_t length;
	size_t i;
	int status;
	int same;
	int wanted;

	/* The lengths about the limit, and one far past it, with each ending. */
	for (length = 250U; length <= 600U; length++) {
		if (length == 261U)
			length = 600U;
		for (i = 0U; i < sizeof(endings) / sizeof(endings[0]); i++) {
			memset(input, 'p', length);
			(void)snprintf(input + length, sizeof(input) - length, "%s", endings[i]);
			put_file(RDPD_NTLM_USERS_PATH, "alice:old\nbob:secret\n");
			status = add_user("alice", input);

			/* The last ending is a part of the password, three bytes more. */
			wanted = length <= 255U;
			if (i == 3U)
				wanted = length + 3U <= 255U;
			same = file_is("alice:old\nbob:secret\n");
			if (wanted)
				check(status == 0 && !same, "password length", "taken");
			else
				check(status == 1 && same, "password length", "refused");
		}
	}
}

/* A file that is there but cannot be opened stays as it is. */
static void
test_unreadable(void)
{
	int status;
	int same;
	int gone;

	/* The command fails, and the old users are still there. */
	put_file(RDPD_NTLM_USERS_PATH, "bob:secret\n");
	open_error = EACCES;
	status = add_user("alice", "new\n");
	open_error = 0;
	same = file_is("bob:secret\n");
	gone = temporary_is_gone();
	check(status == 1, "unreadable", "the command fails");
	check(same, "unreadable", "the users are kept");
	check(gone, "unreadable", "no unfinished file");
}

/* A file that cannot be read to its end stays as it is. */
static void
test_read_error(void)
{
	int status;
	int same;
	int gone;
	long limit;

	/* The error comes at once, in the middle of a line, and between two lines. */
	put_file(RDPD_NTLM_USERS_PATH, "bob:secret\ncarol:secret\n");
	for (limit = 0; limit <= 11; limit++) {
		read_limit = limit;
		status = add_user("alice", "new\n");
		read_limit = -1;
		same = file_is("bob:secret\ncarol:secret\n");
		gone = temporary_is_gone();
		check(status == 1, "read error", "the command fails");
		check(same, "read error", "the users are kept");
		check(gone, "read error", "no unfinished file");
	}
}

/* Lines longer than the server's buffer are kept or left out whole. */
static void
test_long_lines(void)
{
	static char before[2048];
	static char after[2048 + sizeof(ALICE_NEW)];
	static char filler[601];
	size_t length;
	int status;
	int same;

	/* Every length about the buffer's, with the user's name where the next piece would start. */
	for (length = 500U; length <= 520U; length++) {
		memset(filler, 'x', sizeof(filler));
		filler[length] = '\0';

		/* Another user's long line keeps its end, which looks like the user's line. */
		(void)snprintf(before, sizeof(before), "bob:%salice:tail\ncarol:y\n", filler);
		(void)snprintf(after, sizeof(after), "%s%s", before, ALICE_NEW);
		put_file(RDPD_NTLM_USERS_PATH, before);
		status = add_user("alice", "new\n");
		same = file_is(after);
		check(status == 0 && same, "long", "another user's line is kept whole");

		/* The user's own long line goes with all its pieces. */
		(void)snprintf(before, sizeof(before), "alice:%sbob:tail\ncarol:y\n", filler);
		put_file(RDPD_NTLM_USERS_PATH, before);
		status = add_user("alice", "new\n");
		same = file_is("carol:y\n" ALICE_NEW);
		check(status == 0 && same, "long", "the user's line goes whole");
	}
}

/* The rest of a line longer than the server's buffer is not read as an entry. */
static void
test_long_lines_read(void)
{
	static char text[2048];
	static char filler[1101];
	size_t length;
	int status;
	int found;
	int usable;
	int wanted;

	/* Every length about the buffer's and about twice it, for another user's line and for a comment. */
	for (length = 500U; length <= 1030U; length++) {
		if (length == 521U)
			length = 1010U;
		memset(filler, 'x', sizeof(filler));
		filler[length] = '\0';

		/* What looks like alice's line lets nobody in, and carol's own line does. */
		(void)snprintf(text, sizeof(text), "bob:%salice:tail\ncarol:y\n", filler);
		put_file(RDPD_NTLM_USERS_PATH, text);
		found = signs_in("alice", "tail");
		check(!found, "long read", "the end of another's line lets nobody in");
		status = cmd_has_user("alice");
		check(status == 1, "long read", "the end of another's line is no user");
		found = signs_in("carol", "y");
		check(found, "long read", "the line after it lets its user in");
		status = cmd_has_user("carol");
		check(status == 0, "long read", "the line after it is a user");

		/* The end of a comment offers no NLA. */
		(void)snprintf(text, sizeof(text), "#%salice:tail\n", filler);
		put_file(RDPD_NTLM_USERS_PATH, text);
		found = ntlm_users_scan(NULL, NULL);
		check(!found, "long read", "the end of a comment is no usable entry");

		/* A password whose line does not fit in the buffer is unusable, not cut to what fits. */
		(void)snprintf(text, sizeof(text), "bob:%s\n", filler);
		put_file(RDPD_NTLM_USERS_PATH, text);
		found = signs_in("bob", filler);
		usable = ntlm_users_scan(NULL, NULL);
		wanted = length + 5U < 512U;
		check(found == wanted, "long read", "a password is used only whole");
		check(usable == wanted, "long read", "a cut password alone is no usable entry");
	}
}

/* Tells whether the hash the users file gives for the user is that of the password. */
static int
signs_in(
	const char *name,
	const char *password)
{
	uint8_t given[16];
	uint8_t wanted[16];
	int found;
	int differs;

	/* The server asks for the hash as it does for a client. */
	found = cb_on_ntlm_lookup(NULL, "", name, given);
	if (found != 0)
		return 0;

	/* The client's hash must be the same. */
	rdp_ntlm_nt_hash(password, wanted);
	differs = memcmp(given, wanted, sizeof(wanted));
	if (differs != 0)
		return 0;

	/* Succeeded: the password is the user's. */
	return 1;
}

/* A password and a hash let their user in, and a broken hash lets nobody in. */
static void
test_entries(void)
{
	static const char *const broken[] = {
		"ntlm:",
		"ntlm:6e65",
		"ntlm:6e6577000000000000000000000000a",
		"ntlm:6e6577000000000000000000000000aaa",
		"ntlm:6e6577000000000000000000000000ag",
	};
	static char line[128];
	size_t i;
	int found;
	int usable;

	/* The two forms of an entry. */
	put_file(RDPD_NTLM_USERS_PATH, "bob:secret\n" ALICE_NEW);
	found = signs_in("bob", "secret");
	check(found, "entries", "a password");
	found = signs_in("alice", "new");
	check(found, "entries", "a hash");
	found = signs_in("alice", "secret");
	check(!found, "entries", "another password");

	/* A broken hash is neither a hash nor a password, and does not offer NLA. */
	for (i = 0U; i < sizeof(broken) / sizeof(broken[0]); i++) {
		(void)snprintf(line, sizeof(line), "bob:%s\n", broken[i]);
		put_file(RDPD_NTLM_USERS_PATH, line);
		found = signs_in("bob", broken[i]);
		check(!found, "entries", broken[i]);
		usable = ntlm_users_scan(NULL, NULL);
		check(!usable, "entries", "a broken hash alone is no usable entry");

		/* A good entry after it is found. */
		(void)snprintf(line, sizeof(line), "bob:%s\ncarol:secret\n", broken[i]);
		put_file(RDPD_NTLM_USERS_PATH, line);
		usable = ntlm_users_scan(NULL, NULL);
		check(usable, "entries", "the next entry is usable");
	}
}

/* The socket of an accepted connection closes on exec. */
static void
test_accept(void)
{
	struct sockaddr_in address;
	socklen_t size;
	int listening;
	int client;
	int accepted;
	int flags;
	int rc;

	/* A listening socket of the loopback, on a port of the system's choice. */
	listening = socket(AF_INET, SOCK_STREAM, 0);
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	rc = bind(listening, (struct sockaddr *)&address, sizeof(address));
	check(rc == 0, "setup", "bind");
	rc = listen(listening, 1);
	check(rc == 0, "setup", "listen");
	size = sizeof(address);
	rc = getsockname(listening, (struct sockaddr *)&address, &size);
	check(rc == 0, "setup", "getsockname");

	/* A client's connection waits in the queue. */
	client = socket(AF_INET, SOCK_STREAM, 0);
	rc = connect(client, (struct sockaddr *)&address, sizeof(address));
	check(rc == 0, "setup", "connect");
	if (rc != 0)
		return;

	/* The server takes it. */
	accepted = accept_client(listening);
	flags = fcntl(accepted, F_GETFD);
	check(accepted >= 0 && (flags & FD_CLOEXEC) != 0, "accept", "closes on exec");

	/* A socket that is not listening gives none. */
	flags = accept_client(client);
	check(flags == -1, "accept", "an error is told");
	(void)close(accepted);
	(void)close(client);
	(void)close(listening);
}

/*
 * Runs the groups of checks and reports.
 */
int
main(void)
{
	/* Nothing fails until a test asks for it. */
	read_limit = -1;
	(void)mkdir(TEST_DIR "/state", 0700);
	(void)mkdir(TEST_DIR "/state/rdpd", 0700);

	/* The groups. */
	test_add();
	test_other_password();
	test_empty_password();
	test_password_length();
	test_unreadable();
	test_read_error();
	test_long_lines();
	test_long_lines_read();
	test_entries();
	test_accept();
	printf("rdpd-users: %u checks, %u failures\n", checks, failures);
	if (failures != 0U) {
		printf("rdpd-users: FAIL\n");
		return 1;
	}

	/* Succeeded is told only when no check failed. */
	printf("rdpd-users: PASS\n");

	/* Succeeded: all checks held. */
	return 0;
}
