/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of storage/download-name.c: the names a download is given
 * from the headers, the link and the URL, and the way it is put in a folder
 * without writing over what is there.  Run as browser-download-name-host-test
 * WORK_DIR; every expected value is written out by hand.
 */

#include "storage/download-name.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* How many checks failed. */
static int failures;

static void check(const char *label, int holds);
static void name_case(const char *label, const char *headers, const char *asked, const char *url, const char *type, const char *expected);
static void long_name(void);
static void path_join(char *out, size_t room, const char *folder, const char *name);
static void make_file(const char *folder, const char *name, const char *text);
static int file_holds(const char *folder, const char *name, const char *text);
static int is_there(const char *folder, const char *name);
static void save_case(const char *label, const char *folder, const char *name, const char *partial_expected, const char *final_expected);
static void places(const char *work);

/* Counts a check that did not hold. */
static void
check(
	const char *label,
	int holds)
{
	/* A check that fails is named. */
	if (!holds) {
		printf("FAIL: %s\n", label);
		failures++;
	}
}

/* Names a download from the given sources and compares the name. */
static void
name_case(
	const char *label,
	const char *headers,
	const char *asked,
	const char *url,
	const char *type,
	const char *expected)
{
	struct wb_download_source source;
	struct wb_buffer name;
	int error;
	int same;

	/* The sources, with the lengths the callers give. */
	memset(&source, 0, sizeof(source));
	source.headers = headers;
	if (headers != NULL)
		source.headers_length = strlen(headers);
	source.asked = asked;
	source.url = url;
	source.type = type;
	if (type != NULL)
		source.type_length = strlen(type);

	/* Makes the name. */
	wb_buffer_init(&name);
	error = wb_download_name(&source, &name);
	check(label, error == 0);
	same = strcmp(wb_buffer_string(&name), expected);
	if (same != 0)
		printf("  %s: got \"%s\", expected \"%s\"\n", label, wb_buffer_string(&name), expected);
	check(label, same == 0);
	wb_buffer_release(&name);
}

/* 300 times a three-byte character and ".pdf": 240 bytes at most, cut between characters, the extension kept. */
static void
long_name(void)
{
	struct wb_download_source source;
	struct wb_buffer name;
	struct wb_buffer asked;
	struct wb_buffer expected;
	int index;
	int error;

	/* 300 characters of three bytes each, then the extension. */
	wb_buffer_init(&asked);
	for (index = 0; index < 300; index++)
		(void)wb_buffer_append_string(&asked, "\xe8\xa1\xa8");
	(void)wb_buffer_append_string(&asked, ".pdf");

	/* 240 - 4 is 236, and 78 whole characters are 234 bytes: 238 in all. */
	wb_buffer_init(&expected);
	for (index = 0; index < 78; index++)
		(void)wb_buffer_append_string(&expected, "\xe8\xa1\xa8");
	(void)wb_buffer_append_string(&expected, ".pdf");

	/* Names it. */
	memset(&source, 0, sizeof(source));
	source.asked = wb_buffer_string(&asked);
	wb_buffer_init(&name);
	error = wb_download_name(&source, &name);
	check("long name", error == 0);
	check("long name is 238 bytes", name.length == 238U);
	check("long name is the whole characters and .pdf", strcmp(wb_buffer_string(&name), wb_buffer_string(&expected)) == 0);
	wb_buffer_release(&name);
	wb_buffer_release(&expected);
	wb_buffer_release(&asked);
}

/* Writes folder/name. */
static void
path_join(
	char *out,
	size_t room,
	const char *folder,
	const char *name)
{
	/* The test's paths are short. */
	snprintf(out, room, "%s/%s", folder, name);
}

/* Makes a file holding the text. */
static void
make_file(
	const char *folder,
	const char *name,
	const char *text)
{
	char path[4096];
	FILE *file;

	/* Writes it. */
	path_join(path, sizeof(path), folder, name);
	file = fopen(path, "wb");
	check("make file", file != NULL);
	if (file == NULL)
		return;
	fputs(text, file);
	fclose(file);
}

/* Whether folder/name holds exactly the text. */
static int
file_holds(
	const char *folder,
	const char *name,
	const char *text)
{
	char path[4096];
	char read_back[64];
	FILE *file;
	size_t count;

	/* Reads it back. */
	path_join(path, sizeof(path), folder, name);
	file = fopen(path, "rb");
	if (file == NULL)
		return 0;
	count = fread(read_back, 1U, sizeof(read_back) - 1U, file);
	fclose(file);
	read_back[count] = '\0';
	return strcmp(read_back, text) == 0;
}

/* Whether anything is at folder/name, a dangling link too. */
static int
is_there(
	const char *folder,
	const char *name)
{
	struct stat status;
	char path[4096];

	/* Looks at the name itself. */
	path_join(path, sizeof(path), folder, name);
	return lstat(path, &status) == 0;
}

/* Saves "new" under name and checks the ".part" name and the final name. */
static void
save_case(
	const char *label,
	const char *folder,
	const char *name,
	const char *partial_expected,
	const char *final_expected)
{
	struct wb_buffer partial;
	struct wb_buffer final_path;
	char expected[4096];
	FILE *file;
	int error;

	/* Begins: the ".part" name. */
	wb_buffer_init(&partial);
	wb_buffer_init(&final_path);
	error = wb_download_begin(folder, name, &partial, &file);
	check(label, error == 0);
	if (error != 0) {
		printf("  %s: begin %d\n", label, error);
		return;
	}
	path_join(expected, sizeof(expected), folder, partial_expected);
	check(label, strcmp(wb_buffer_string(&partial), expected) == 0);
	check(label, is_there(folder, partial_expected));
	fputs("new", file);
	fclose(file);

	/* Finishes: the final name. */
	error = wb_download_finish(folder, name, wb_buffer_string(&partial), &final_path);
	check(label, error == 0);
	path_join(expected, sizeof(expected), folder, final_expected);
	if (strcmp(wb_buffer_string(&final_path), expected) != 0)
		printf("  %s: got \"%s\", expected \"%s\"\n", label, wb_buffer_string(&final_path), expected);
	check(label, strcmp(wb_buffer_string(&final_path), expected) == 0);
	check(label, file_holds(folder, final_expected, "new"));
	check(label, !is_there(folder, partial_expected));
	wb_buffer_release(&final_path);
	wb_buffer_release(&partial);
}

/* The second table: putting files in folders. */
static void
places(
	const char *work)
{
	struct wb_buffer partial;
	struct wb_buffer final_path;
	char folder[1024];
	char path[4096];
	char link_path[4096];
	char name[64];
	FILE *file;
	unsigned number;
	int error;

	/* A new folder for every case, and one that is not there yet. */
	snprintf(folder, sizeof(folder), "%s/run.XXXXXX", work);
	if (mkdtemp(folder) == NULL) {
		check("work folder", 0);
		return;
	}

	/* Nothing is there: a.zip.part, then a.zip. */
	snprintf(path, sizeof(path), "%s/first", folder);
	save_case("missing folder is made", path, "a.zip", "a.zip.part", "a.zip");

	/* a.zip is there: a (1).  Then (1) is there too: (2). */
	save_case("a.zip taken", path, "a.zip", "a (1).zip.part", "a (1).zip");
	save_case("a (1).zip taken", path, "a.zip", "a (2).zip.part", "a (2).zip");
	check("the first stays", file_holds(path, "a.zip", "new"));

	/* a.zip.part (another download's) is there, without a.zip. */
	snprintf(path, sizeof(path), "%s/parts", folder);
	save_case("seed", path, "seed", "seed.part", "seed");
	make_file(path, "a.zip.part", "theirs");
	save_case("a.zip.part taken", path, "a.zip", "a (1).zip.part", "a (1).zip");
	check("their .part is left alone", file_holds(path, "a.zip.part", "theirs"));
	check("no a.zip was made", !is_there(path, "a.zip"));

	/* A double extension, and a name without one. */
	make_file(path, "a.tar.gz", "theirs");
	save_case("a.tar.gz taken", path, "a.tar.gz", "a (1).tar.gz.part", "a (1).tar.gz");
	make_file(path, "README", "theirs");
	save_case("README taken", path, "README", "README (1).part", "README (1)");

	/* Another program makes a.zip while the download is written. */
	snprintf(path, sizeof(path), "%s/race", folder);
	wb_buffer_init(&partial);
	wb_buffer_init(&final_path);
	error = wb_download_begin(path, "a.zip", &partial, &file);
	check("race begin", error == 0);
	if (error == 0) {
		fputs("new", file);
		fclose(file);
		make_file(path, "a.zip", "theirs");
		error = wb_download_finish(path, "a.zip", wb_buffer_string(&partial), &final_path);
		check("race finish", error == 0);
		check("race goes to (1)", strstr(wb_buffer_string(&final_path), "/a (1).zip") != NULL);
		check("race leaves theirs", file_holds(path, "a.zip", "theirs"));
		check("race keeps ours", file_holds(path, "a (1).zip", "new"));
	}

	/* A symbolic link, to a file and to nothing, is left as it is. */
	snprintf(path, sizeof(path), "%s/link", folder);
	save_case("seed link folder", path, "target", "target.part", "target");
	path_join(link_path, sizeof(link_path), path, "a.zip");
	check("make link", symlink("target", link_path) == 0);
	save_case("a.zip is a link", path, "a.zip", "a (1).zip.part", "a (1).zip");
	check("linked file unchanged", file_holds(path, "target", "new"));
	path_join(link_path, sizeof(link_path), path, "b.zip");
	check("make dangling link", symlink("nowhere", link_path) == 0);
	save_case("b.zip is a dangling link", path, "b.zip", "b (1).zip.part", "b (1).zip");
	check("nothing made at the link's target", !is_there(path, "nowhere"));

	/* Every number to 999 is taken. */
	snprintf(path, sizeof(path), "%s/full", folder);
	save_case("full seed", path, "a.zip", "a.zip.part", "a.zip");
	for (number = 1; number <= 999U; number++) {
		snprintf(name, sizeof(name), "a (%u).zip", number);
		make_file(path, name, "x");
	}
	error = wb_download_begin(path, "a.zip", &partial, &file);
	check("999 taken is EEXIST", error == EEXIST);
	check("999 taken opens nothing", file == NULL);
	check("999 taken names nothing", partial.length == 0);

	/* A name that would leave the folder is refused, and a missing .part leaves no empty file. */
	error = wb_download_begin(path, "../x", &partial, &file);
	check("a separator is refused", error == EINVAL);
	error = wb_download_begin(path, "..", &partial, &file);
	check("the parent is refused", error == EINVAL);
	snprintf(path, sizeof(path), "%s/gone", folder);
	save_case("gone seed", path, "seed", "seed.part", "seed");
	error = wb_download_finish(path, "q.zip", "/nonexistent/q.zip.part", &final_path);
	check("a missing .part is ENOENT", error == ENOENT);
	check("no empty file stays", !is_there(path, "q.zip"));
	wb_buffer_release(&final_path);
	wb_buffer_release(&partial);
}

/*
 * Runs the two tables.
 */
int
main(
	int argc,
	char **argv)
{
	/* The folder the files are made in. */
	if (argc != 2) {
		printf("usage: %s WORK_DIR\n", argv[0]);
		return 2;
	}

	/* The header's quoted and extended names. */
	name_case("quoted name", "Content-Type: x/y\nContent-Disposition: attachment; filename=\"a b.pdf\"\n", NULL, NULL, NULL, "a b.pdf");
	name_case("filename* first", "Content-Disposition: attachment; filename=a.pdf; filename*=UTF-8''%E8%A1%A8.pdf\n", NULL, NULL, NULL, "\xe8\xa1\xa8.pdf");
	name_case("ISO-8859-1 extended", "content-disposition: attachment; filename*=ISO-8859-1''caf%E9.txt\n", NULL, NULL, NULL, "caf\xc3\xa9.txt");
	name_case("bytes not UTF-8", "Content-Disposition: attachment; filename=\"caf\xe9.txt\"\n", NULL, NULL, NULL, "caf\xc3\xa9.txt");
	name_case("path in name", "Content-Disposition: attachment; filename=\"../../etc/passwd\"\n", NULL, NULL, NULL, "passwd");
	name_case("Windows path in name", "Content-Disposition: attachment; filename=\"C:\\\\x\\\\y.txt\"\n", NULL, NULL, NULL, "y.txt");
	name_case("empty filename", "Content-Disposition: attachment; filename=\"\"\n", "r.csv", "https://h/u", NULL, "r.csv");
	name_case("URL part", NULL, NULL, "https://h/d/%E8%A1%A8.zip?x=1", NULL, "\xe8\xa1\xa8.zip");
	name_case("nothing, a type", NULL, NULL, "https://h/", "application/pdf", "download.pdf");
	name_case("type adds csv", NULL, "report", NULL, "text/csv; charset=utf-8", "report.csv");
	name_case("octet-stream adds nothing", NULL, "report", NULL, "application/octet-stream", "report");
	name_case("empty type adds nothing", NULL, "report", NULL, "", "report");
	name_case("direction mark", NULL, "a\xe2\x80\xae" "fdp.exe", NULL, NULL, "a_fdp.exe");
	name_case("colon and question", NULL, "a:b?.txt", NULL, NULL, "a_b_.txt");
	name_case("newline", NULL, "a\nb.txt", NULL, NULL, "a_b.txt");
	name_case("leading dot", NULL, ".bashrc", NULL, NULL, "_bashrc");
	name_case("trailing dots and spaces", NULL, "x. .", NULL, NULL, "x");
	name_case("dot dot goes on", NULL, "..", "https://h/z.bin", NULL, "z.bin");
	name_case("dot dot alone", NULL, "..", NULL, NULL, "download");
	name_case("reserved con", NULL, "con.txt", NULL, NULL, "_con.txt");
	name_case("reserved LPT1", NULL, "LPT1", NULL, NULL, "_LPT1");

	/* More of the rules the two tables stand on. */
	name_case("data URL gives nothing", NULL, NULL, "data:text/plain,a/b.txt", NULL, "download");
	name_case("blob URL gives nothing", NULL, NULL, "blob:https://h/1234", NULL, "download");
	name_case("escaped slash in URL", NULL, NULL, "https://h/a%2F..%2Fb.txt#f", NULL, "b.txt");
	name_case("broken byte in extended", "Content-Disposition: attachment; filename*=UTF-8''a%FF.txt\n", NULL, NULL, NULL, "a_.txt");
	name_case("unknown charset", "Content-Disposition: attachment; filename*=KOI8-R''a.txt; filename=b.txt\n", NULL, NULL, NULL, "b.txt");
	name_case("quote with semicolon", "Content-Disposition: attachment; filename=\"a;b.txt\"; size=3\n", NULL, NULL, NULL, "a;b.txt");

	/* A long name. */
	long_name();

	/* The folder table. */
	places(argv[1]);

	/* The verdict. */
	printf("browser-download-name-host-test: %d failure(s)\n", failures);
	return failures != 0;
}
