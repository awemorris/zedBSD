/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of passkey-tpm's store.c: the account, the copy of /etc/passkey,
 * the account's line of kind tpm, the mark of what must not change, the other
 * accounts' parent digests, the rewrite of the file and the removal of what a
 * cut-off change left.  The expected values are worked out from the description
 * of the functions (tpm.h), not from the code under test; the digests are
 * those of another program's SHA-256.
 *
 * The accounts and /etc/passkey are files of the test's own directory
 * (tests/passkey-tpm-host.h); no file of the host's is read.
 */

#include "userland/base/passkey-tpm/tpm.h"

#include "userland/base/passkey/passkey.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The file of accounts of the stand-ins, and the marker of another owner. */
#define TEST_ACCOUNTS	TPM_TEST_DIR "/accounts"
#define TEST_OWNER	TPM_TEST_DIR "/owner-other"

/* The first line of /etc/passkey. */
#define TEST_HEADER	"# zedBSD passkey 1\n"

/* The decided fields of a line of kind tpm behind the account's name, user ID and kind, without the date. */
#define TEST_KEY \
	"1:o:5HEllos7cQSfvEgC0eQKceoTWd7Pq6z3CzRYgDfU_ww:AFgAIwALAAQAcgAAABAAGAALAAMAEAAgaxfR8uEsQkf4vOblY6RA8ncDfYEt6zOg9KE5RdiYwpYAIE_jQuL-Gn-bjufrSnwPnhYrzjNXazFezsu2QGg3v1H1:AAQBAgME"

/* The account's lines of the two kinds, a second one of kind tpm, and the other person's. */
#define TEST_TPM	"awe:1000:tpm:" TEST_KEY ":2026-01-02"
#define TEST_TPM_SECOND	"awe:1000:tpm:" TEST_KEY ":2026-01-03"
#define TEST_PIN	"awe:1000:pin:$6$saltsalt$pinhash"
#define TEST_BOB_TPM	"bob:1001:tpm:" TEST_KEY ":2026-01-02"
#define TEST_BOB_PIN	"bob:1001:pin:$6$saltsalt$pinhash"

/* Another person's line made under another parent key: the first character of its parent's digest differs. */
#define TEST_CAROL_OTHER \
	"carol:1002:tpm:1:o:AHEllos7cQSfvEgC0eQKceoTWd7Pq6z3CzRYgDfU_ww:AFgAIwALAAQAcgAAABAAGAALAAMAEAAgaxfR8uEsQkf4vOblY6RA8ncDfYEt6zOg9KE5RdiYwpYAIE_jQuL-Gn-bjufrSnwPnhYrzjNXazFezsu2QGg3v1H1:AAQBAgME:2026-01-02"

/* The new line that a rewrite puts into the file. */
#define TEST_NEW	"awe:1000:tpm:" TEST_KEY ":2026-02-03"

/* The largest file /etc/passkey that is read. */
#define TEST_FILE_LARGEST	65535U

/* The text of one file that the test writes. */
static char test_text[70000];

/* The checks made and the ones that failed, for the last line of the run. */
static unsigned test_checks;
static unsigned test_failures;

static void test_check(int holds, const char *what);
static void test_bytes(const char *hex, uint8_t *bytes, size_t size);
static void test_write_file(const char *path, const char *text, size_t length, mode_t mode);
static void test_passkey(const char *text, mode_t mode);
static void test_accounts_file(void);
static void test_account(const char *name, uid_t uid, int usable, const char *shadow);
static void test_accounts(void);
static void test_line(const char *text, uid_t uid, int expected, const char *what);
static void test_lines(void);
static void test_load(void);
static void test_mark_is(const struct tpm_account *account, const char *text, const char *hex, const char *what);
static void test_mark_differs(const struct tpm_account *account, const char *text, const char *hex, const char *what);
static void test_marks(void);
static void test_wipe(void);
static void test_parent_is(const char *text, const uint8_t *parent, int expected, const char *what);
static void test_parents(void);
static void test_file_is(const char *text, const char *what);
static void test_replace(const char *before, int expected, const char *after, const char *what);
static void test_replaces(void);
static void test_path(char *path, size_t size, const char *name);
static int test_there(const char *name);
static void test_sweeps(void);

/*
 * Runs every section and tells how many checks failed.
 */
int
main(
	void)
{
	/* The accounts the stand-ins know. */
	test_accounts_file();

	/* The sections: a file that is not there comes first, while there is none. */
	test_load();
	test_accounts();
	test_lines();
	test_marks();
	test_wipe();
	test_parents();
	test_replaces();
	test_sweeps();

	/* The count of the run. */
	(void)printf("passkey-tpm-store-host-test: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	(void)printf("passkey-tpm-store-host-test: PASS\n");
	return 0;
}

/* Counts one check and names it when it does not hold. */
static void
test_check(
	int holds,
	const char *what)
{
	/* Counted, and named when it failed. */
	test_checks++;
	if (!holds) {
		test_failures++;
		(void)printf("FAIL: %s\n", what);
	}
}

/* Turns a decided value in hexadecimal into bytes. */
static void
test_bytes(
	const char *hex,
	uint8_t *bytes,
	size_t size)
{
	size_t index;
	unsigned value;

	/* Two digits a byte. */
	for (index = 0U; index < size; index++) {
		value = 0U;
		(void)sscanf(hex + 2U * index, "%2x", &value);
		bytes[index] = (uint8_t)value;
	}
}

/* Writes a file of the test's directory with the mode. */
static void
test_write_file(
	const char *path,
	const char *text,
	size_t length,
	mode_t mode)
{
	ssize_t written;
	int descriptor;
	int error;

	/* The file, emptied when it is there. */
	descriptor = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	test_check(descriptor >= 0, "a file of the test opens");
	if (descriptor < 0)
		return;

	/* Its text. */
	written = write(descriptor, text, length);
	test_check(written == (ssize_t)length, "the file is written");

	/* Its mode, whatever the mask of the run is. */
	error = fchmod(descriptor, mode);
	test_check(error == 0, "the file has its mode");
	(void)close(descriptor);
}

/* Writes /etc/passkey. */
static void
test_passkey(
	const char *text,
	mode_t mode)
{
	/* A mode that does not let the owner write is lifted first. */
	(void)chmod(PASSKEY_FILE, 0600);
	test_write_file(PASSKEY_FILE, text, strlen(text), mode);
}

/* Writes the accounts that the stand-ins of the system know. */
static void
test_accounts_file(
	void)
{
	static const char accounts[] =
	    "awe 1000 $6$saltsalt$passwordhash -1\n"
	    "key 1001 *passkey -1\n"
	    "locked 1002 !$6$saltsalt$passwordhash -1\n"
	    "star 1003 * -1\n"
	    "stars 1004 *passkey2 -1\n"
	    "bang 1005 ! -1\n"
	    "empty 1006 - -1\n"
	    "service 999 $6$saltsalt$passwordhash -1\n"
	    "past 1007 $6$saltsalt$passwordhash 1\n"
	    "future 1008 $6$saltsalt$passwordhash 100000\n"
	    "noshadow 1009\n"
	    "unreadable 1010 ?\n"
	    "keyservice 999 *passkey -1\n"
	    "keypast 1011 *passkey 1\n"
	    "other 1012 $6$other$passwordhash -1\n";

	/* The file the stand-ins read. */
	test_write_file(TEST_ACCOUNTS, accounts, strlen(accounts), 0600);
}

/* Expects an account to read with its user ID, whether it may sign in, and the digest of its shadow field. */
static void
test_account(
	const char *name,
	uid_t uid,
	int usable,
	const char *shadow)
{
	struct tpm_account account;
	uint8_t digest[PK_SHA256_SIZE];
	char what[128];
	int same;
	int error;

	/* A pattern that shows what was not filled. */
	memset(&account, 0xa5, sizeof(account));

	/* Found. */
	error = tpm_account_find(name, &account);
	(void)snprintf(what, sizeof(what), "account %s is found", name);
	test_check(error == 0, what);

	/* Its user ID and whether it may sign in. */
	(void)snprintf(what, sizeof(what), "account %s has its user ID", name);
	test_check(account.uid == uid, what);
	(void)snprintf(what, sizeof(what), "account %s may sign in or not", name);
	test_check(account.usable == usable, what);

	/* The digest of its shadow field. */
	test_bytes(shadow, digest, sizeof(digest));
	same = memcmp(account.shadow, digest, sizeof(digest));
	(void)snprintf(what, sizeof(what), "account %s has the digest of its field", name);
	test_check(same == 0, what);
}

/* The accounts. */
static void
test_accounts(
	void)
{
	static const char hashed[] = "d5c839af60590c2db6fe26a8572e4a199dce1a0235e5b0255374cb0e52c93b74";
	static const char none[] = "0ef0bffddb554fc1eaa41ebc4a7dbd8e66dc691bee7628984e49ee18951a0fda";
	static const char empty[] = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
	struct tpm_account account;
	int error;

	/* A person with a password, and one with none who has a key or a PIN. */
	test_account("awe", 1000, 1, hashed);
	test_account("key", 1001, 1, none);

	/* Locked, without a password, or with another word. */
	test_account("locked", 1002, 0, "8985e61057314ddeec6afdf3517da605232363e0653cdfc5cf5cdd5c92319ec3");
	test_account("star", 1003, 0, "684888c0ebb17f374298b65ee2807526c066094c701bcc7ebbe1c1095f494fc1");
	test_account("stars", 1004, 0, "02ddf4ec0e8dea1155ffc90dededd0c84ff70b20c5c07bdd330a87eb2122c703");
	test_account("bang", 1005, 0, "bb7208bc9b5d7c04f1236a82a0093a5e33f40423d5ba8d4266f7092c3ba43b62");
	test_account("empty", 1006, 0, empty);

	/* Below the first user ID of a person. */
	test_account("service", 999, 0, hashed);
	test_account("keyservice", 999, 0, none);

	/* Expired, or with the day still ahead. */
	test_account("past", 1007, 0, hashed);
	test_account("keypast", 1011, 0, none);
	test_account("future", 1008, 1, hashed);

	/* No shadow line, or one that cannot be read. */
	test_account("noshadow", 1009, 0, empty);
	test_account("unreadable", 1010, 0, empty);

	/* A name that is no account's. */
	error = tpm_account_find("nobody-here", &account);
	test_check(error == ENOENT, "an unknown name is ENOENT");
}

/* Writes a file, loads it and expects an answer for the line of awe. */
static void
test_line(
	const char *text,
	uid_t uid,
	int expected,
	const char *what)
{
	struct tpm_line line;
	int error;

	/* The file, as root's alone. */
	test_passkey(text, 0600);
	error = tpm_store_load();
	test_check(error == 0, "the file of a line test loads");

	/* The line's answer. */
	error = tpm_store_line("awe", uid, &line);
	test_check(error == expected, what);
}

/* The account's line of kind tpm. */
static void
test_lines(
	void)
{
	struct tpm_line line;
	uint8_t parent[TPM_PARENT_SIZE];
	char long_line[5000];
	char text[12000];
	int same;
	int error;

	/* The one line that reads, with what it says. */
	test_passkey(TEST_HEADER TEST_TPM "\n", 0600);
	error = tpm_store_load();
	test_check(error == 0, "a file with one line loads");
	memset(&line, 0, sizeof(line));
	error = tpm_store_line("awe", 1000, &line);
	test_check(error == 0, "one line of kind tpm reads");
	test_check(line.uid == 1000, "the line's user ID");
	same = strcmp(line.date, "2026-01-02");
	test_check(same == 0, "the line's date");
	test_check(line.public_part.size == 90U, "the line's public part");
	test_check(line.private_part.size == 6U, "the line's private part");
	test_bytes("e47125968b3b7104", parent, 8U);
	same = memcmp(line.parent, parent, 8U);
	test_check(same == 0, "the line's parent digest");

	/* A file without the line's kind, or with nothing at all. */
	test_line(TEST_HEADER TEST_PIN "\n", 1000, ENOENT, "a PIN alone is not a line of kind tpm");
	test_line(TEST_HEADER, 1000, ENOENT, "a file of its header only has no line");
	test_line("", 1000, ENOENT, "an empty file has no line");

	/* A PIN next to it, before or after, makes the PIN the one. */
	test_line(TEST_HEADER TEST_PIN "\n" TEST_TPM "\n", 1000, ENOENT, "a PIN before the line wins");
	test_line(TEST_HEADER TEST_TPM "\n" TEST_PIN "\n", 1000, ENOENT, "a PIN after the line wins");

	/* The line of another version, and two lines. */
	test_line(TEST_HEADER "awe:1000:tpm:2:o:x:y:z:2026-01-02\n", 1000, EINVAL, "another version does not read");
	test_line(TEST_HEADER TEST_TPM "\n" TEST_TPM_SECOND "\n", 1000, EINVAL, "two lines do not read");
	test_line(TEST_HEADER TEST_TPM "\nawe:1000:tpm:bad\n", 1000, EINVAL, "two lines, one of them bad");

	/* The same name with another user ID. */
	test_line(TEST_HEADER TEST_TPM "\n", 1001, ENOENT, "a line of another user ID is not the account's");

	/* The other person's lines change nothing. */
	test_line(TEST_HEADER TEST_BOB_TPM "\n" TEST_TPM "\n" TEST_BOB_PIN "\n", 1000, 0, "another person's lines");

	/* A line longer than an account's line may be, also one longer than passkey's requests. */
	memset(long_line, 'A', sizeof(long_line));
	(void)memcpy(long_line, "awe:1000:tpm:", 13U);
	long_line[TPM_LINE_MAX] = '\0';
	(void)snprintf(text, sizeof(text), "%s%s\n", TEST_HEADER, long_line);
	test_line(text, 1000, EINVAL, "a line of the longest size is too long");
	(void)snprintf(text, sizeof(text), "%s%s\n%s\n", TEST_HEADER, long_line, TEST_TPM);
	test_line(text, 1000, EINVAL, "a long line beside a good one");
	long_line[TPM_LINE_MAX] = 'A';
	long_line[4500] = '\0';
	(void)snprintf(text, sizeof(text), "%s%s\n", TEST_HEADER, long_line);
	test_line(text, 1000, EINVAL, "a line longer than passkey's requests");
}

/* Reading /etc/passkey whole. */
static void
test_load(
	void)
{
	static const mode_t refused[] = { 0640, 0604, 0620, 0610, 0601, 0660 };
	static const mode_t taken[] = { 0600, 0400, 0700 };
	struct tpm_line line;
	size_t index;
	size_t size;
	int error;

	/* No file is an empty one; its mode is not looked at. */
	error = tpm_store_load();
	test_check(error == 0, "a missing file is empty");
	error = tpm_store_line("awe", 1000, &line);
	test_check(error == ENOENT, "a missing file has no line");

	/* Files of root's alone. */
	for (index = 0U; index < sizeof(taken) / sizeof(taken[0]); index++) {
		test_passkey(TEST_HEADER TEST_TPM "\n", taken[index]);
		error = tpm_store_load();
		test_check(error == 0, "a file of root's alone loads");
		error = tpm_store_line("awe", 1000, &line);
		test_check(error == 0, "its line is there");
	}

	/* Files that others can touch give EPERM, and the earlier copy is gone. */
	for (index = 0U; index < sizeof(refused) / sizeof(refused[0]); index++) {
		test_passkey(TEST_HEADER TEST_TPM "\n", 0600);
		error = tpm_store_load();
		test_check(error == 0, "a good file loads before the bad one");
		test_passkey(TEST_HEADER TEST_TPM "\n", refused[index]);
		error = tpm_store_load();
		test_check(error == EPERM, "a file open to group or others is refused");
		error = tpm_store_line("awe", 1000, &line);
		test_check(error == ENOENT, "a refused file leaves no line");
	}

	/* A file of another owner. */
	test_passkey(TEST_HEADER TEST_TPM "\n", 0600);
	test_write_file(TEST_OWNER, "1", 1U, 0600);
	error = tpm_store_load();
	test_check(error == EPERM, "a file not of root's is refused");
	test_write_file(TEST_OWNER, "", 0U, 0600);
	error = tpm_store_load();
	test_check(error == 0, "a file of root's loads again");

	/* The largest file that is read, with the line at its end. */
	size = 0U;
	while (size + 100U < TEST_FILE_LARGEST - sizeof(TEST_TPM) - 1U) {
		memset(test_text + size, 'x', 99U);
		test_text[size] = '#';
		test_text[size + 99U] = '\n';
		size += 100U;
	}
	memset(test_text + size, 'x', TEST_FILE_LARGEST - sizeof(TEST_TPM) - size);
	test_text[size] = '#';
	test_text[TEST_FILE_LARGEST - sizeof(TEST_TPM) - 1U] = '\n';
	(void)memcpy(test_text + TEST_FILE_LARGEST - sizeof(TEST_TPM), TEST_TPM "\n", sizeof(TEST_TPM));
	test_write_file(PASSKEY_FILE, test_text, TEST_FILE_LARGEST, 0600);
	error = tpm_store_load();
	test_check(error == 0, "a file of 65,535 bytes loads");
	error = tpm_store_line("awe", 1000, &line);
	test_check(error == 0, "the line at the end of the largest file is read");

	/* One byte more. */
	test_text[TEST_FILE_LARGEST] = '\n';
	test_write_file(PASSKEY_FILE, test_text, TEST_FILE_LARGEST + 1U, 0600);
	error = tpm_store_load();
	test_check(error == EFBIG, "a file of 65,536 bytes is too large");
	error = tpm_store_line("awe", 1000, &line);
	test_check(error == ENOENT, "a file too large leaves no line");
}

/* Loads a file and expects the decided mark. */
static void
test_mark_is(
	const struct tpm_account *account,
	const char *text,
	const char *hex,
	const char *what)
{
	uint8_t expected[PK_SHA256_SIZE];
	uint8_t mark[PK_SHA256_SIZE];
	int same;
	int error;

	/* The file. */
	test_passkey(text, 0600);
	error = tpm_store_load();
	test_check(error == 0, "the file of a mark loads");

	/* Its mark. */
	memset(mark, 0, sizeof(mark));
	error = tpm_store_mark("awe", account, mark);
	test_check(error == 0, "a mark is made");
	test_bytes(hex, expected, sizeof(expected));
	same = memcmp(mark, expected, sizeof(mark));
	test_check(same == 0, what);
}

/* Loads a file and expects a mark other than the decided one. */
static void
test_mark_differs(
	const struct tpm_account *account,
	const char *text,
	const char *hex,
	const char *what)
{
	uint8_t other[PK_SHA256_SIZE];
	uint8_t mark[PK_SHA256_SIZE];
	int same;
	int error;

	/* The file. */
	test_passkey(text, 0600);
	error = tpm_store_load();
	test_check(error == 0, "the file of a mark loads");

	/* Its mark. */
	memset(mark, 0, sizeof(mark));
	error = tpm_store_mark("awe", account, mark);
	test_check(error == 0, "a mark is made");
	test_bytes(hex, other, sizeof(other));
	same = memcmp(mark, other, sizeof(mark));
	test_check(same != 0, what);
}

/* The one hash of what must not change. */
static void
test_marks(
	void)
{
	/* SHA-256(SHA-256(field) || the PIN's line and NUL || the tpm line and NUL), and with a NUL for a kind without a line. */
	static const char both[] = "5acb7b7e92ec92fc75955342b5b9c62268f71414513220b2bee27fa41bc767cf";
	static const char neither[] = "d9574f01331ff9cd0962b9ac7196fbd047ce4611ed8dfeaca43892b3df35d028";
	static const char two[] = "839530fa9d2a50cd3171bc2b489272d324b85f20851af7b2777e3deacb5e1541";
	static const char big[] = "e00475fffbaeddf1c774dc3672ab19b5d8d2797fb77c7c4135ecdd619e87809d";
	static const char others[] =
	    TEST_HEADER
	    TEST_BOB_PIN "\n"
	    "awe:1000:fido2:abc:def:0:rp:label:2026-01-01\n"
	    TEST_PIN "\n"
	    "awe:1000:options:methods=password:key-pin=1:key-touch=1\n"
	    "awe:1000:recovery:xyz\n"
	    TEST_BOB_TPM "\n"
	    TEST_TPM "\n"
	    "awe:1001:tpm:other-user-id\n"
	    "awe:1001:pin:other-user-id\n";
	struct tpm_account account;
	struct tpm_account changed;
	int error;

	/* The account, whose field is the one the decided marks were made with. */
	error = tpm_account_find("awe", &account);
	test_check(error == 0, "the account of the marks is found");

	/* The PIN's line and the tpm line, in this order whatever the file's order. */
	test_mark_is(&account, TEST_HEADER TEST_PIN "\n" TEST_TPM "\n", both, "the mark of both lines");
	test_mark_is(&account, TEST_HEADER TEST_TPM "\n" TEST_PIN "\n", both, "the order of the file does not count");

	/* Nothing else counts. */
	test_mark_is(&account, others, both, "other lines and other people do not count");

	/* A kind without a line, and no file's lines at all. */
	test_mark_is(&account, TEST_HEADER, neither, "a mark without lines");

	/* All lines of a kind, in the file's order. */
	test_mark_is(&account, TEST_HEADER TEST_TPM "\n" TEST_TPM_SECOND "\n", two, "two lines of a kind");
	test_mark_differs(&account, TEST_HEADER TEST_TPM_SECOND "\n" TEST_TPM "\n", two, "the order of a kind's lines counts");

	/* A change of the PIN's line, of the tpm line, or of the shadow field. */
	test_mark_differs(&account, TEST_HEADER TEST_PIN "x\n" TEST_TPM "\n", both, "a changed PIN changes the mark");
	test_mark_differs(&account, TEST_HEADER TEST_PIN "\n" TEST_TPM_SECOND "\n", both, "a changed tpm line changes the mark");
	test_mark_differs(&account, TEST_HEADER TEST_TPM "\n", both, "a removed PIN changes the mark");
	test_mark_differs(&account, TEST_HEADER TEST_PIN "\n", both, "a removed tpm line changes the mark");
	error = tpm_account_find("other", &changed);
	test_check(error == 0, "another field is found");
	changed.uid = account.uid;
	test_mark_differs(&changed, TEST_HEADER TEST_PIN "\n" TEST_TPM "\n", both, "a changed password changes the mark");

	/* The largest file, which is one line of the kind without a line end. */
	memset(test_text, 'A', TEST_FILE_LARGEST);
	(void)memcpy(test_text, "awe:1000:tpm:", 13U);
	test_text[TEST_FILE_LARGEST] = '\0';
	test_mark_is(&account, test_text, big, "the mark of the largest line");
}

/* Wiping the copy. */
static void
test_wipe(
	void)
{
	struct tpm_line line;
	int error;

	/* A file that has its line. */
	test_passkey(TEST_HEADER TEST_TPM "\n", 0600);
	error = tpm_store_load();
	test_check(error == 0, "the file before the wipe loads");
	error = tpm_store_line("awe", 1000, &line);
	test_check(error == 0, "the line is there before the wipe");

	/* Nothing of it is left. */
	tpm_store_wipe();
	error = tpm_store_line("awe", 1000, &line);
	test_check(error == ENOENT, "no line is there after the wipe");
}

/* Loads a file and expects an answer for awe's comparison of a parent's digest with the other accounts'. */
static void
test_parent_is(
	const char *text,
	const uint8_t *parent,
	int expected,
	const char *what)
{
	int error;

	/* The file. */
	test_passkey(text, 0600);
	error = tpm_store_load();
	test_check(error == 0, "the file of a parent test loads");

	/* The answer. */
	error = tpm_store_parent("awe", parent);
	test_check(error == expected, what);
}

/* The parent's digest against the other accounts' lines. */
static void
test_parents(
	void)
{
	struct tpm_line line;
	uint8_t parent[TPM_PARENT_SIZE];
	char long_line[5000];
	char text[12000];
	int error;

	/* The digest of the lines made from TEST_KEY, as a line of it reads. */
	test_passkey(TEST_HEADER TEST_BOB_TPM "\n", 0600);
	error = tpm_store_load();
	test_check(error == 0, "the file of the digest loads");
	memset(&line, 0, sizeof(line));
	error = tpm_store_line("bob", 1001, &line);
	test_check(error == 0, "the digest's line reads");
	memcpy(parent, line.parent, sizeof(parent));

	/* No line of another account: nothing to compare with. */
	test_parent_is("", parent, ENOENT, "an empty file has no other line");
	test_parent_is(TEST_HEADER, parent, ENOENT, "a header only has no other line");
	test_parent_is(TEST_HEADER TEST_TPM "\n", parent, ENOENT, "the account's own line is not another's");
	test_parent_is(TEST_HEADER "awe:2000:tpm:bad\n", parent, ENOENT, "the name's line under another user ID is not another's");
	test_parent_is(TEST_HEADER TEST_BOB_PIN "\nbob:1001:fido2:a:b:0:rp:x:2026-01-01\nbob:1001:tpmx:1\nbob:1001:tp:1\n",
	    parent, ENOENT, "other kinds are not lines of the key");
	test_parent_is(TEST_HEADER "# " TEST_BOB_TPM "\n", parent, ENOENT, "a comment is no line");

	/* One line of the same digest among the others is enough. */
	test_parent_is(TEST_HEADER TEST_BOB_TPM "\n", parent, 0, "another account's line of the same parent");
	test_parent_is(TEST_HEADER TEST_CAROL_OTHER "\n" TEST_BOB_TPM "\n", parent, 0, "the same parent behind another");
	test_parent_is(TEST_HEADER TEST_BOB_TPM "\n" TEST_CAROL_OTHER "\n", parent, 0, "the same parent before another");
	test_parent_is(TEST_HEADER "dave:1003:tpm:2:o:x:y:z:2026-01-02\n" TEST_BOB_TPM "\n", parent, 0,
	    "the same parent beside a line that does not read");
	test_parent_is(TEST_HEADER TEST_BOB_TPM, parent, 0, "a last line without an end");

	/* Lines of other accounts, none with the digest. */
	test_parent_is(TEST_HEADER TEST_CAROL_OTHER "\n", parent, EACCES, "another parent");
	test_parent_is(TEST_HEADER TEST_CAROL_OTHER "\n" TEST_TPM "\n", parent, EACCES, "the account's own line does not count");
	test_parent_is(TEST_HEADER "dave:1003:tpm:2:o:x:y:z:2026-01-02\n", parent, EACCES, "a line that does not read is there");
	test_parent_is(TEST_HEADER "dave:1003:tpm\n", parent, EACCES, "a line of the kind without fields is there");
	test_parent_is(TEST_HEADER "aw:1000:tpm:bad\n", parent, EACCES, "a name that starts like the account's is another");
	test_parent_is(TEST_HEADER "awex:1000:tpm:bad\n", parent, EACCES, "a longer name is another");

	/* A line too long to be read is there too. */
	memset(long_line, 'A', sizeof(long_line));
	(void)memcpy(long_line, "dave:1003:tpm:", 14U);
	long_line[4500] = '\0';
	(void)snprintf(text, sizeof(text), "%s%s\n", TEST_HEADER, long_line);
	test_parent_is(text, parent, EACCES, "a long line of another account");
}

/* Expects /etc/passkey to be exactly the text, and root's alone. */
static void
test_file_is(
	const char *text,
	const char *what)
{
	static char found[70000];
	struct stat status;
	ssize_t got;
	int descriptor;
	int error;

	/* Its mode. */
	error = stat(PASSKEY_FILE, &status);
	test_check(error == 0 && (status.st_mode & 07777) == 0600, "the file has mode 0600");

	/* Its bytes. */
	descriptor = open(PASSKEY_FILE, O_RDONLY);
	test_check(descriptor >= 0, "the file opens");
	if (descriptor < 0)
		return;
	got = read(descriptor, found, sizeof(found));
	(void)close(descriptor);
	test_check(got == (ssize_t)strlen(text) && memcmp(found, text, strlen(text)) == 0, what);
}

/* Writes a file, loads it, puts the new line in and expects the answer and the file behind it. */
static void
test_replace(
	const char *before,
	int expected,
	const char *after,
	const char *what)
{
	int error;

	/* The file, as it was read. */
	test_passkey(before, 0600);
	error = tpm_store_load();
	test_check(error == 0, "the file before a rewrite loads");

	/* The rewrite. */
	error = tpm_store_replace("awe", TEST_NEW);
	test_check(error == expected, what);
	test_file_is(after, what);
}

/* The one rewrite of /etc/passkey. */
static void
test_replaces(
	void)
{
	static char large[70000];
	static char result[70000];
	size_t size;
	int error;

	/* The account's lines of the kinds tpm and pin go, the new line comes at the end, all else stays in order. */
	test_replace(TEST_HEADER
	    TEST_BOB_PIN "\n"
	    TEST_PIN "\n"
	    "awe:1000:fido2:abc:def:0:rp:label:2026-01-01\n"
	    "# a comment\n"
	    "awe:1000:options:methods=password:key-pin=1:key-touch=1\n"
	    TEST_TPM "\n"
	    "awe:1000:recovery:xyz\n"
	    "awex:1003:pin:x\n"
	    "awe:999:pin:an-earlier-user-id\n"
	    TEST_BOB_TPM "\n",
	    0,
	    TEST_HEADER
	    TEST_BOB_PIN "\n"
	    "awe:1000:fido2:abc:def:0:rp:label:2026-01-01\n"
	    "# a comment\n"
	    "awe:1000:options:methods=password:key-pin=1:key-touch=1\n"
	    "awe:1000:recovery:xyz\n"
	    "awex:1003:pin:x\n"
	    TEST_BOB_TPM "\n"
	    TEST_NEW "\n",
	    "the account's PIN and key give way to the new line");

	/* Nothing of the account's yet, no line at all, and no header. */
	test_replace(TEST_HEADER TEST_BOB_TPM "\n", 0, TEST_HEADER TEST_BOB_TPM "\n" TEST_NEW "\n",
	    "the new line beside another's");
	test_replace("", 0, TEST_HEADER TEST_NEW "\n", "the new line in an empty file");
	test_replace(TEST_BOB_PIN, 0, TEST_HEADER TEST_BOB_PIN "\n" TEST_NEW "\n", "a file without header and end");

	/* A missing file is made, root's alone. */
	error = unlink(PASSKEY_FILE);
	test_check(error == 0, "the test's file goes");
	error = tpm_store_load();
	test_check(error == 0, "a missing file loads as empty");
	error = tpm_store_replace("awe", TEST_NEW);
	test_check(error == 0, "a missing file is written");
	test_file_is(TEST_HEADER TEST_NEW "\n", "the made file has the header and the line");

	/* A later version is not written. */
	test_replace("# zedBSD passkey 2\n" TEST_PIN "\n", EROFS, "# zedBSD passkey 2\n" TEST_PIN "\n",
	    "a later version stays as it is");

	/* A change that cannot be written leaves the file; root could write into the closed directory. */
	if (getuid() != 0) {
		test_passkey(TEST_HEADER TEST_PIN "\n" TEST_BOB_TPM "\n", 0600);
		error = tpm_store_load();
		test_check(error == 0, "the file before a failed rewrite loads");
		error = chmod(TPM_TEST_DIR, 0500);
		test_check(error == 0, "the directory is closed to writing");
		error = tpm_store_replace("awe", TEST_NEW);
		test_check(error == EACCES, "a rewrite without room for the new file fails");
		error = chmod(TPM_TEST_DIR, 0700);
		test_check(error == 0, "the directory opens again");
		test_file_is(TEST_HEADER TEST_PIN "\n" TEST_BOB_TPM "\n", "a failed rewrite leaves the file");
	}

	/* A file that would grow past what can be read stays as it is. */
	size = strlen(TEST_HEADER);
	(void)memcpy(large, TEST_HEADER, size);
	while (size + 100U < TEST_FILE_LARGEST - 50U) {
		memset(large + size, 'x', 99U);
		large[size] = '#';
		large[size + 99U] = '\n';
		size += 100U;
	}
	large[size] = '\0';
	test_replace(large, EFBIG, large, "a result too large to be read is not written");

	/* The largest result that can be read is written: the header, comments and the new line to 65,535 bytes. */
	size = strlen(TEST_HEADER);
	(void)memcpy(large, TEST_HEADER, size);
	while (size + 200U < TEST_FILE_LARGEST - strlen(TEST_NEW "\n")) {
		memset(large + size, 'x', 99U);
		large[size] = '#';
		large[size + 99U] = '\n';
		size += 100U;
	}
	memset(large + size, 'x', TEST_FILE_LARGEST - strlen(TEST_NEW "\n") - size);
	large[size] = '#';
	large[TEST_FILE_LARGEST - strlen(TEST_NEW "\n") - 1U] = '\n';
	large[TEST_FILE_LARGEST - strlen(TEST_NEW "\n")] = '\0';
	(void)memcpy(result, large, strlen(large));
	(void)memcpy(result + strlen(large), TEST_NEW "\n", sizeof(TEST_NEW "\n"));
	test_check(strlen(result) == TEST_FILE_LARGEST, "the largest result has 65,535 bytes");
	test_replace(large, 0, result, "a result of 65,535 bytes is written");
	error = tpm_store_load();
	test_check(error == 0, "the largest result loads again");
}

/* Gives the path of a file beside /etc/passkey. */
static void
test_path(
	char *path,
	size_t size,
	const char *name)
{
	(void)snprintf(path, size, "%s/%s", TPM_TEST_DIR, name);
}

/* Tells whether a name is there beside /etc/passkey, as a file, a directory or a link. */
static int
test_there(
	const char *name)
{
	struct stat status;
	char path[512];
	int result;

	test_path(path, sizeof(path), name);
	result = lstat(path, &status);
	return result == 0;
}

/* Removing what a cut-off change left beside the file. */
static void
test_sweeps(
	void)
{
	char path[512];
	char other[512];
	int error;

	/* What a change may leave: files of its name with six characters. */
	test_path(path, sizeof(path), ".account.Ab12Cd");
	test_write_file(path, "old", 3U, 0600);
	test_path(path, sizeof(path), ".account.zzzzzz");
	test_write_file(path, "old", 3U, 0000);

	/* What is not of that name, or not such a file. */
	test_path(path, sizeof(path), ".account.abc");
	test_write_file(path, "x", 1U, 0600);
	test_path(path, sizeof(path), ".account.1234567");
	test_write_file(path, "x", 1U, 0600);
	test_path(path, sizeof(path), "x.account.abcdef");
	test_write_file(path, "x", 1U, 0600);
	test_path(path, sizeof(path), ".accounts.abcde");
	test_write_file(path, "x", 1U, 0600);
	test_path(path, sizeof(path), ".account.folder");
	error = mkdir(path, 0700);
	test_check(error == 0, "a directory of the name is made");
	test_path(path, sizeof(path), ".account.symlnk");
	error = symlink("passkey", path);
	test_check(error == 0, "a symbolic link of the name is made");
	test_path(path, sizeof(path), ".account.linked");
	test_write_file(path, "x", 1U, 0600);
	test_path(other, sizeof(other), "linked-too");
	error = link(path, other);
	test_check(error == 0, "a second link is made");

	/* A file that is not root's stays. */
	test_path(path, sizeof(path), ".account.strang");
	test_write_file(path, "x", 1U, 0600);
	test_write_file(TEST_OWNER, "1", 1U, 0600);
	tpm_store_sweep();
	test_check(test_there(".account.strang"), "a file that is not root's stays");
	test_check(test_there(".account.Ab12Cd"), "no file goes while its owner is another");
	test_write_file(TEST_OWNER, "", 0U, 0600);

	/* The sweep. */
	tpm_store_sweep();
	test_check(!test_there(".account.Ab12Cd"), "a left file goes");
	test_check(!test_there(".account.zzzzzz"), "a left file without a mode goes");
	test_check(!test_there(".account.strang"), "a left file of root's goes");
	test_check(test_there(".account.abc"), "a shorter name stays");
	test_check(test_there(".account.1234567"), "a longer name stays");
	test_check(test_there("x.account.abcdef"), "another start stays");
	test_check(test_there(".accounts.abcde"), "another word stays");
	test_check(test_there(".account.folder"), "a directory stays");
	test_check(test_there(".account.symlnk"), "a symbolic link stays");
	test_check(test_there(".account.linked") && test_there("linked-too"), "a file of two links stays");
	test_check(test_there("passkey") && test_there("accounts"), "the files themselves stay");
}
