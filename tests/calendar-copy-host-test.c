/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of Calendar's copies (core/copy.c): the name of a calendar made
 * here, the writing of a copy, and copies of events and series read from
 * iCalendar text, whose turns are compared with the turns of the source.
 */

#include "userland/desktop/calendar/core/copy.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The most turns a case lists, and the range they are listed in. */
#define TEST_TURN_MAX 64

/* One turn a copy should have: its moment, its title and its first alarm. */
struct test_turn {
	long long start;
	const char *title;
	int alarm;
};

/* The turns listed from a group. */
struct test_list {
	struct test_turn turns[TEST_TURN_MAX];
	char titles[TEST_TURN_MAX][64];
	size_t count;
};

static int failures;
static const char *current_case = "";
static int spoil_read;

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

ssize_t test_copy_read(int fd, void *bytes, size_t length);
static void test_check(int ok, int line, const char *text);
static void test_names(void);
static void test_name(const char *wanted, const char *expected);
static void test_name_refused(const char *wanted);
static void test_writes(const char *folder);
static size_t test_entries(const char *folder);
static void test_known(void);
static void test_unknown(void);
static void test_meetings(void);
static void test_raw(void);
static struct ce_group *test_group(const char *text);
static long long test_at(int year, int month, int day, int hour, int minute);
static char *test_copy(const struct ce_group *group, const char *raw, unsigned *lacks);
static void test_turns(const struct ce_group *group, const struct test_turn *wanted, size_t count);
static int test_turn_each(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end);
static size_t test_count(const char *text, const char *piece);
static void test_no_others(const char *text);
static void test_add_turn(struct ce_group *group, const char *name, long long start, long long length);

/* Runs the cases under the given folder. */
int
main(
	int argc,
	char **argv)
{
	char folder[512];
	char *made;

	if (argc < 2)
		return 2;
	(void)snprintf(folder, sizeof(folder), "%s/folder-XXXXXX", argv[1]);
	made = mkdtemp(folder);
	if (made == NULL)
		return 2;

	test_names();
	test_writes(folder);
	test_known();
	test_unknown();
	test_meetings();
	test_raw();

	if (failures != 0) {
		printf("calendar-copy: FAIL (%d)\n", failures);
		return 1;
	}
	printf("calendar-copy: PASS\n");

	return 0;
}

/* Reads back for the writer, changing a byte when the case asks. */
ssize_t
test_copy_read(
	int fd,
	void *bytes,
	size_t length)
{
	ssize_t got;

	got = read(fd, bytes, length);
	if (got > 0 && spoil_read != 0)
		((char *)bytes)[0] ^= 1;

	return got;
}

/* Counts a failed check and says where it was. */
static void
test_check(
	int ok,
	int line,
	const char *text)
{
	if (ok != 0)
		return;
	failures++;
	if (failures <= 40)
		printf("FAIL line %d [%s]: %s\n", line, current_case, text);
}

/* C1: what is left of a wanted name. */
static void
test_names(void)
{
	char name[CE_COPY_NAME_MAX + 1U];
	char wanted[256];
	size_t length;
	size_t i;
	int error;

	current_case = "names";
	test_name("Work", "Work");
	test_name("  Work \t", "Work");
	test_name("a/b", "a-b");
	test_name("..", "--");
	test_name(".x", "-x");
	test_name("x.y", "x.y");
	test_name("a\001b\177", "a-b-");
	test_name("Memos 2", "Memos 2");
	test_name_refused("Memos");
	test_name_refused("memos");
	test_name_refused(" MEMOS ");
	test_name_refused("");
	test_name_refused("   ");

	/* 200 bytes of kana (3 bytes each) are cut between two characters. */
	length = 0;
	for (i = 0; i < 66U; i++) {
		memcpy(wanted + length, "\343\201\202", 3U);
		length += 3U;
	}
	wanted[length] = '\0';
	error = ce_copy_name(wanted, name);
	CHECK(error == 0);
	CHECK(strlen(name) == 120U);
	CHECK(strncmp(name, wanted, 120U) == 0);

	/* A cut inside a character takes the whole character away. */
	(void)snprintf(wanted, sizeof(wanted), "%s", "ab");
	length = 2U;
	for (i = 0; i < 40U; i++) {
		memcpy(wanted + length, "\343\201\202", 3U);
		length += 3U;
	}
	wanted[length] = '\0';
	error = ce_copy_name(wanted, name);
	CHECK(error == 0);
	CHECK(strlen(name) == 119U);
}

/* Checks what a wanted name becomes. */
static void
test_name(
	const char *wanted,
	const char *expected)
{
	char name[CE_COPY_NAME_MAX + 1U];
	int error;

	error = ce_copy_name(wanted, name);
	CHECK(error == 0);
	if (error != 0)
		return;
	CHECK(strcmp(name, expected) == 0);
}

/* Checks that a wanted name is refused. */
static void
test_name_refused(
	const char *wanted)
{
	char name[CE_COPY_NAME_MAX + 1U];
	int error;

	error = ce_copy_name(wanted, name);
	CHECK(error == EINVAL);
}

/* C2: a copy is written once, and nothing is left when it fails. */
static void
test_writes(
	const char *folder)
{
	static const char first[] = "BEGIN:VCALENDAR\r\nEND:VCALENDAR\r\n";
	static const char second[] = "other\r\n";
	char path[600];
	char temporary[600];
	char bytes[128];
	struct stat found;
	ssize_t got;
	size_t count;
	int status;
	int error;
	int fd;

	current_case = "write";
	error = ce_copy_write(folder, "one.ics", first, strlen(first));
	CHECK(error == 0);
	(void)snprintf(path, sizeof(path), "%s/one.ics", folder);
	status = stat(path, &found);
	CHECK(status == 0 && (found.st_mode & 0777) == 0600);
	CHECK(test_entries(folder) == 1U);

	/* The same name again is refused and keeps its bytes. */
	error = ce_copy_write(folder, "one.ics", second, strlen(second));
	CHECK(error == EEXIST);
	fd = open(path, O_RDONLY);
	got = fd < 0 ? -1 : read(fd, bytes, sizeof(bytes));
	CHECK(got == (ssize_t)strlen(first) && memcmp(bytes, first, strlen(first)) == 0);
	if (fd >= 0)
		(void)close(fd);

	/* A left temporary file stays as it was. */
	(void)snprintf(temporary, sizeof(temporary), "%s/.two.ics.new", folder);
	fd = open(temporary, O_WRONLY | O_CREAT | O_EXCL, 0600);
	CHECK(fd >= 0 && write(fd, "kept", 4) == 4);
	if (fd >= 0)
		(void)close(fd);
	error = ce_copy_write(folder, "two.ics", second, strlen(second));
	CHECK(error == 0);
	status = stat(temporary, &found);
	CHECK(status == 0 && found.st_size == 4);
	CHECK(test_entries(folder) == 3U);

	/* What reads back otherwise is not kept. */
	spoil_read = 1;
	error = ce_copy_write(folder, "three.ics", second, strlen(second));
	spoil_read = 0;
	CHECK(error == EIO);
	CHECK(test_entries(folder) == 3U);

	/* A folder that cannot be written leaves nothing. */
	status = chmod(folder, 0500);
	CHECK(status == 0);
	count = test_entries(folder);
	error = ce_copy_write(folder, "four.ics", second, strlen(second));
	if (geteuid() != 0)
		CHECK(error == EACCES);
	(void)chmod(folder, 0700);
	if (geteuid() != 0)
		CHECK(test_entries(folder) == count);

	/* A name that would leave the folder is refused. */
	error = ce_copy_write(folder, "a/b.ics", second, strlen(second));
	CHECK(error == EINVAL);
	error = ce_copy_write(folder, ".hidden", second, strlen(second));
	CHECK(error == EINVAL);
}

/* Counts the entries of a folder, the hidden ones too. */
static size_t
test_entries(
	const char *folder)
{
	struct dirent *entry;
	DIR *open_folder;
	size_t count;

	open_folder = opendir(folder);
	if (open_folder == NULL)
		return 0;
	count = 0;
	for (;;) {
		entry = readdir(open_folder);
		if (entry == NULL)
			break;
		if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0)
			count++;
	}
	(void)closedir(open_folder);

	return count;
}

/* C3: events and series whose zones are known keep every turn. */
static void
test_known(void)
{
	static const char series[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:series-1\r\nSUMMARY:weekly\r\n"
		"DTSTART;TZID=Asia/Tokyo:20270104T100000\r\nDTEND;TZID=Asia/Tokyo:20270104T110000\r\n"
		"RRULE:FREQ=WEEKLY;COUNT=4\r\nEXDATE;TZID=Asia/Tokyo:20270111T100000\r\n"
		"RDATE;TZID=Asia/Tokyo:20270106T150000\r\n"
		"BEGIN:VALARM\r\nACTION:DISPLAY\r\nDESCRIPTION:x\r\nTRIGGER:-PT10M\r\nEND:VALARM\r\n"
		"END:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:series-1\r\nSUMMARY:moved\r\nRECURRENCE-ID;TZID=Asia/Tokyo:20270118T100000\r\n"
		"DTSTART;TZID=Asia/Tokyo:20270119T130000\r\nDTEND;TZID=Asia/Tokyo:20270119T140000\r\n"
		"BEGIN:VALARM\r\nACTION:DISPLAY\r\nDESCRIPTION:x\r\nTRIGGER:-PT5M\r\nEND:VALARM\r\n"
		"END:VEVENT\r\nEND:VCALENDAR\r\n";
	static const char days[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:days-1\r\nSUMMARY:trip\r\n"
		"DTSTART;VALUE=DATE:20270210\r\nDTEND;VALUE=DATE:20270213\r\n"
		"X-KEILAND-ALARM:NONE\r\nX-KEILAND-COPIED-FROM:first-one\r\n"
		"END:VEVENT\r\nEND:VCALENDAR\r\n";
	static const char floating[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:float-1\r\nSUMMARY:lunch\r\n"
		"DTSTART:20270301T120000\r\nDTEND:20270302T130000\r\nURL:https://example.invalid/a\r\n"
		"END:VEVENT\r\nEND:VCALENDAR\r\n";
	struct test_turn weekly[4];
	struct test_turn trip[1];
	struct test_turn lunch[1];
	struct ce_group *group;
	struct ce_group *copy;
	unsigned lacks;
	char *text;

	current_case = "series";
	weekly[0].start = test_at(2027, 1, 4, 1, 0);
	weekly[0].title = "weekly";
	weekly[0].alarm = 10;
	weekly[1].start = test_at(2027, 1, 6, 6, 0);
	weekly[1].title = "weekly";
	weekly[1].alarm = 10;
	weekly[2].start = test_at(2027, 1, 19, 4, 0);
	weekly[2].title = "moved";
	weekly[2].alarm = 5;
	weekly[3].start = test_at(2027, 1, 25, 1, 0);
	weekly[3].title = "weekly";
	weekly[3].alarm = 10;
	group = test_group(series);
	test_turns(group, weekly, 4U);
	text = test_copy(group, NULL, &lacks);
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK(lacks == 0U);
		CHECK(test_count(text, "\r\nUID:new-uid\r\n") == 2U);
		CHECK(test_count(text, "\r\nUID:series-1\r\n") == 0U);
		CHECK(test_count(text, "\r\nX-KEILAND-COPIED-FROM:series-1\r\n") == 2U);
		CHECK(test_count(text, "RRULE:FREQ=WEEKLY;COUNT=4") == 1U);
		copy = test_group(text);
		test_turns(copy, weekly, 4U);
		ce_group_free(copy);
		free(text);
	}
	ce_group_free(group);

	current_case = "days";
	trip[0].start = test_at(2027, 2, 10, 0, 0);
	trip[0].title = "trip";
	trip[0].alarm = -1;
	group = test_group(days);
	text = test_copy(group, NULL, &lacks);
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK(lacks == 0U);
		CHECK(test_count(text, "DTSTART;VALUE=DATE:20270210\r\n") == 1U);
		CHECK(test_count(text, "DTEND;VALUE=DATE:20270213\r\n") == 1U);
		CHECK(test_count(text, "X-KEILAND-ALARM:NONE") == 1U);
		CHECK(test_count(text, "X-KEILAND-COPIED-FROM:first-one\r\n") == 1U);
		copy = test_group(text);
		test_turns(copy, trip, 1U);
		ce_group_free(copy);
		free(text);
	}
	ce_group_free(group);

	current_case = "floating";
	lunch[0].start = test_at(2027, 3, 1, 12, 0);
	lunch[0].title = "lunch";
	lunch[0].alarm = -1;
	group = test_group(floating);
	text = test_copy(group, NULL, &lacks);
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK(lacks == 0U);
		CHECK(test_count(text, "\r\nDTSTART:20270301T120000\r\n") == 1U);
		CHECK(test_count(text, "\r\nDTEND:20270302T130000\r\n") == 1U);
		CHECK(test_count(text, "\r\nURL:https://example.invalid/a\r\n") == 1U);
		copy = test_group(text);
		test_turns(copy, lunch, 1U);
		ce_group_free(copy);
		free(text);
	}
	ce_group_free(group);
}

/* C4: a zone nobody knows is written by the moment, and a series as its turns. */
static void
test_unknown(void)
{
	static const char single[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:town-1\r\nSUMMARY:visit\r\n"
		"DTSTART;TZID=Nowhere/Town:20270301T090000\r\nDTEND;TZID=Nowhere/Town:20270301T100000\r\n"
		"END:VEVENT\r\nEND:VCALENDAR\r\n";
	static const char series[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:town-2\r\nSUMMARY:call\r\nDESCRIPTION:line\r\n"
		"DTSTART;TZID=Nowhere/Town:20270405T090000\r\nDTEND;TZID=Nowhere/Town:20270405T093000\r\n"
		"RRULE:FREQ=WEEKLY;COUNT=3\r\n"
		"END:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:town-2\r\nSUMMARY:call late\r\nRECURRENCE-ID;TZID=Nowhere/Town:20270412T090000\r\n"
		"DTSTART;TZID=Nowhere/Town:20270412T150000\r\nDTEND;TZID=Nowhere/Town:20270412T153000\r\n"
		"END:VEVENT\r\nEND:VCALENDAR\r\n";
	struct test_turn visit[1];
	struct test_turn calls[3];
	struct ce_group *group;
	struct ce_group *copy;
	unsigned lacks;
	char *text;
	int error;
	size_t length;

	current_case = "unknown single";
	group = test_group(single);
	group->master->start.instant = test_at(2027, 3, 1, 8, 0);
	group->master->end.instant = test_at(2027, 3, 1, 9, 0);
	visit[0].start = test_at(2027, 3, 1, 8, 0);
	visit[0].title = "visit";
	visit[0].alarm = -1;
	text = test_copy(group, NULL, &lacks);
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK(lacks == 0U);
		CHECK(test_count(text, "\r\nDTSTART:20270301T080000Z\r\n") == 1U);
		CHECK(test_count(text, "\r\nDTEND:20270301T090000Z\r\n") == 1U);
		CHECK(test_count(text, "Nowhere") == 0U);
		copy = test_group(text);
		test_turns(copy, visit, 1U);
		ce_group_free(copy);
		free(text);
	}

	/* Neither a moment nor a zone: it cannot be copied. */
	current_case = "unknown moment";
	group->master->start.instant = CE_NO_INSTANT;
	group->master->end.instant = CE_NO_INSTANT;
	text = NULL;
	length = 0;
	error = ce_copy_ics(group, NULL, "new-uid", 0, &text, &length, &lacks);
	CHECK(error == ENOTSUP);
	CHECK(text == NULL);
	ce_group_free(group);

	/* A series the service spread: three turns, one of them moved. */
	current_case = "unknown series";
	group = test_group(series);
	CHECK(group->change_count == 1U);
	group->spread = 1;
	group->master->start.instant = test_at(2027, 4, 5, 7, 0);
	group->master->end.instant = test_at(2027, 4, 5, 7, 30);
	group->changes[0]->start.instant = test_at(2027, 4, 12, 13, 0);
	group->changes[0]->end.instant = test_at(2027, 4, 12, 13, 30);
	test_add_turn(group, "20270405T090000", test_at(2027, 4, 5, 7, 0), 1800);
	test_add_turn(group, "20270412T090000", test_at(2027, 4, 12, 7, 0), 1800);
	test_add_turn(group, "20270419T090000", test_at(2027, 4, 19, 7, 0), 3600);
	calls[0].start = test_at(2027, 4, 5, 7, 0);
	calls[0].title = "call";
	calls[0].alarm = -1;
	calls[1].start = test_at(2027, 4, 12, 13, 0);
	calls[1].title = "call late";
	calls[1].alarm = -1;
	calls[2].start = test_at(2027, 4, 19, 7, 0);
	calls[2].title = "call";
	calls[2].alarm = -1;
	text = test_copy(group, NULL, &lacks);
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK(lacks == CE_COPY_SPAN);
		CHECK(test_count(text, "RRULE") == 0U);
		CHECK(test_count(text, "Nowhere") == 0U);
		CHECK(test_count(text, "\r\nDTSTART:20270405T070000Z\r\n") == 1U);

		/* The series' notes stay; the changed turn has none of its own. */
		CHECK(test_count(text, "\r\nDESCRIPTION:line\r\n") == 2U);

		/* The longer turn stays a changed one beside the moved one. */
		copy = test_group(text);
		CHECK(copy->change_count == 2U);
		test_turns(copy, calls, 3U);
		ce_group_free(copy);
		free(text);
	}
	ce_group_free(group);
}

/* C5: others are left out, and what is lost is told. */
static void
test_meetings(void)
{
	static const char meeting[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:meet-1\r\nSUMMARY:meet\r\n"
		"DTSTART:20270501T090000Z\r\nDTEND:20270501T100000Z\r\n"
		"ORGANIZER;CN=A:mailto:a@example.invalid\r\n"
		"ATTENDEE;PARTSTAT=ACCEPTED:mailto:b@example.invalid\r\n"
		"ATTENDEE;PARTSTAT=DECLINED:mailto:c@example.invalid\r\n"
		"ATTACH:https://example.invalid/file\r\n"
		"END:VEVENT\r\nEND:VCALENDAR\r\n";
	static const char ruled[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:ruled-1\r\nSUMMARY:daily\r\n"
		"DTSTART:20270601T090000Z\r\nDTEND:20270601T100000Z\r\nRRULE:FREQ=DAILY;COUNT=3\r\n"
		"END:VEVENT\r\nEND:VCALENDAR\r\n";
	static const char head[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
		"BEGIN:VEVENT\r\nUID:long-1\r\nSUMMARY:long\r\n"
		"DTSTART:20270701T090000Z\r\nDTEND:20270701T100000Z\r\nDESCRIPTION:";
	static const char tail[] = "\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
	struct test_turn daily[3];
	struct ce_group *group;
	struct ce_group *copy;
	unsigned lacks;
	char *long_text;
	char *text;
	size_t used;
	size_t i;

	current_case = "meeting";
	group = test_group(meeting);
	CHECK(group->master->person_count == 3U);
	text = test_copy(group, NULL, &lacks);
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK(lacks == (CE_COPY_PEOPLE | CE_COPY_MORE));
		test_no_others(text);
		free(text);
	}
	CHECK(group->master->person_count == 3U);
	ce_group_free(group);

	/* Notes longer than are kept are copied as far as they were read. */
	current_case = "cut";
	long_text = malloc(sizeof(head) + sizeof(tail) + CE_NOTES_MAX + 200U);
	CHECK(long_text != NULL);
	if (long_text == NULL)
		return;
	used = 0;
	memcpy(long_text, head, sizeof(head) - 1U);
	used += sizeof(head) - 1U;
	for (i = 0; i < CE_NOTES_MAX + 100U; i++)
		long_text[used++] = 'n';
	memcpy(long_text + used, tail, sizeof(tail));
	group = test_group(long_text);
	free(long_text);
	text = test_copy(group, NULL, &lacks);
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK(lacks == CE_COPY_CUT);
		free(text);
	}
	ce_group_free(group);

	/* A spread series whose rule is read keeps its rule. */
	current_case = "spread ruled";
	group = test_group(ruled);
	group->spread = 1;
	test_add_turn(group, "20270601T090000", test_at(2027, 6, 1, 9, 0), 3600);
	test_add_turn(group, "20270602T090000", test_at(2027, 6, 2, 9, 0), 3600);
	daily[0].start = test_at(2027, 6, 1, 9, 0);
	daily[0].title = "daily";
	daily[0].alarm = -1;
	daily[1].start = test_at(2027, 6, 2, 9, 0);
	daily[1].title = "daily";
	daily[1].alarm = -1;
	daily[2].start = test_at(2027, 6, 3, 9, 0);
	daily[2].title = "daily";
	daily[2].alarm = -1;
	text = test_copy(group, NULL, &lacks);
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK(lacks == 0U);
		CHECK(test_count(text, "RRULE:FREQ=DAILY;COUNT=3") == 1U);
		copy = test_group(text);
		test_turns(copy, daily, 3U);
		ce_group_free(copy);
		free(text);
	}
	ce_group_free(group);
}

/* C6: the service's own file keeps its other lines, without the others. */
static void
test_raw(void)
{
	static const char raw[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nMETHOD:REQUEST\r\n"
		"BEGIN:VTIMEZONE\r\nTZID:Custom/Plus2\r\nBEGIN:STANDARD\r\nDTSTART:19700101T000000\r\n"
		"TZOFFSETFROM:+0200\r\nTZOFFSETTO:+0200\r\nEND:STANDARD\r\nEND:VTIMEZONE\r\n"
		"BEGIN:VEVENT\r\nUID:raw-1\r\nSUMMARY:old title\r\n"
		"DTSTART;TZID=Custom/Plus2:20270801T090000\r\nDTEND;TZID=Custom/Plus2:20270801T100000\r\n"
		"X-FIRST-UNKNOWN:one\r\nX-SECOND-UNKNOWN;P=q:two\r\n"
		"X-MICROSOFT-SKYPETEAMSMEETINGURL:https://example.invalid/meet\r\n"
		"ORGANIZER:mailto:a@example.invalid\r\n"
		"ATTENDEE:mailto:b@example.invalid\r\nATTENDEE:mailto:c@example.invalid\r\n"
		"BEGIN:VALARM\r\nACTION:DISPLAY\r\nDESCRIPTION:x\r\nTRIGGER:-PT15M\r\nEND:VALARM\r\n"
		"END:VEVENT\r\n"
		"BEGIN:VEVENT\r\nUID:other-1\r\nSUMMARY:someone else\r\nDTSTART:20270901T090000Z\r\n"
		"END:VEVENT\r\nEND:VCALENDAR\r\n";
	struct test_turn turns[1];
	struct ce_group **groups;
	struct ce_group *group;
	struct ce_group *copy;
	struct ce_ics *ics;
	unsigned lacks;
	char *text;
	size_t count;
	int error;

	current_case = "raw";
	error = ce_ics_read(raw, strlen(raw), &ics);
	CHECK(error == 0);
	error = ce_ics_groups(ics, &groups, &count);
	CHECK(error == 0 && count == 2U);
	ce_ics_free(ics);
	if (error != 0 || count != 2U)
		return;
	group = groups[0];
	groups[0] = NULL;
	ce_groups_free(groups, count);
	error = ce_event_text(&group->master->title, "new title");
	CHECK(error == 0);

	turns[0].start = test_at(2027, 8, 1, 7, 0);
	turns[0].title = "new title";
	turns[0].alarm = 15;
	text = test_copy(group, raw, &lacks);
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK(lacks == CE_COPY_PEOPLE);
		test_no_others(text);
		CHECK(test_count(text, "METHOD") == 0U);
		CHECK(test_count(text, "X-MICROSOFT") == 0U);
		CHECK(test_count(text, "X-FIRST-UNKNOWN:one\r\n") == 1U);
		CHECK(test_count(text, "X-SECOND-UNKNOWN;P=q:two\r\n") == 1U);
		CHECK(test_count(text, "SUMMARY:new title\r\n") == 1U);
		CHECK(test_count(text, "old title") == 0U);
		CHECK(test_count(text, "someone else") == 0U);
		CHECK(test_count(text, "TZID:Custom/Plus2") == 1U);
		CHECK(test_count(text, "\r\nUID:new-uid\r\n") == 1U);
		CHECK(test_count(text, "\r\nX-KEILAND-COPIED-FROM:raw-1\r\n") == 1U);
		copy = test_group(text);
		test_turns(copy, turns, 1U);
		ce_group_free(copy);
		free(text);
	}

	/* A file that cannot be used: the copy is made without it, and says so. */
	current_case = "raw broken";
	text = test_copy(group, "not a calendar\r\n", &lacks);
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK(lacks == (CE_COPY_PEOPLE | CE_COPY_MORE));
		test_no_others(text);
		copy = test_group(text);
		test_turns(copy, turns, 1U);
		ce_group_free(copy);
		free(text);
	}
	ce_group_free(group);
}

/* Reads the one group of a text, which must be there. */
static struct ce_group *
test_group(
	const char *text)
{
	struct ce_group **groups;
	struct ce_group *group;
	struct ce_ics *ics;
	size_t count;
	int error;

	ics = NULL;
	error = ce_ics_read(text, strlen(text), &ics);
	groups = NULL;
	count = 0;
	if (error == 0)
		error = ce_ics_groups(ics, &groups, &count);
	ce_ics_free(ics);
	CHECK(error == 0 && count == 1U);
	if (error != 0 || count != 1U) {
		printf("calendar-copy: FAIL (%d)\n", failures);
		exit(1);
	}
	group = groups[0];
	groups[0] = NULL;
	ce_groups_free(groups, count);

	return group;
}

/* Gives the moment of a UTC date and time. */
static long long
test_at(
	int year,
	int month,
	int day,
	int hour,
	int minute)
{
	return (long long)ce_days(year, month, day) * 86400 + hour * 3600 + minute * 60;
}

/* Copies a group under a new UID; NULL when it could not be. */
static char *
test_copy(
	const struct ce_group *group,
	const char *raw,
	unsigned *lacks)
{
	char *text;
	size_t length;
	int error;

	text = NULL;
	length = 0;
	error = ce_copy_ics(group, raw, "new-uid", test_at(2027, 1, 1, 0, 0), &text, &length, lacks);
	CHECK(error == 0);
	if (error != 0)
		return NULL;
	CHECK(length == strlen(text));

	return text;
}

/* Checks the turns of a group, as a reader in UTC sees them. */
static void
test_turns(
	const struct ce_group *group,
	const struct test_turn *wanted,
	size_t count)
{
	static struct test_list list;
	unsigned partly;
	size_t i;
	int error;

	memset(&list, 0, sizeof(list));
	error = ce_group_each(group, test_at(2027, 1, 1, 0, 0), test_at(2028, 1, 1, 0, 0), ce_zone_utc(), test_turn_each, &list, &partly);
	CHECK(error == 0);
	CHECK(list.count == count);
	if (list.count != count) {
		printf("     turns: %zu, wanted %zu\n", list.count, count);
		return;
	}
	for (i = 0; i < count; i++) {
		CHECK(list.turns[i].start == wanted[i].start);
		CHECK(strcmp(list.turns[i].title, wanted[i].title) == 0);
		CHECK(list.turns[i].alarm == wanted[i].alarm);
	}
}

/* Keeps one turn of a listing. */
static int
test_turn_each(
	void *context,
	const struct ce_event *event,
	const struct ce_turn *turn,
	int64_t end)
{
	struct test_list *list;

	(void)end;
	list = context;
	if (list->count >= TEST_TURN_MAX)
		return 1;
	(void)snprintf(list->titles[list->count], sizeof(list->titles[0]), "%s", event->title == NULL ? "" : event->title);
	list->turns[list->count].start = turn->instant;
	list->turns[list->count].title = list->titles[list->count];
	list->turns[list->count].alarm = event->alarm_count == 0 ? -1 : event->alarms[0];
	list->count++;

	return 0;
}

/* Counts where a piece is in a text. */
static size_t
test_count(
	const char *text,
	const char *piece)
{
	const char *at;
	size_t count;

	count = 0;
	at = strstr(text, piece);
	while (at != NULL) {
		count++;
		at = strstr(at + 1, piece);
	}

	return count;
}

/* Checks that no line names another person. */
static void
test_no_others(
	const char *text)
{
	CHECK(test_count(text, "ATTENDEE") == 0U);
	CHECK(test_count(text, "ORGANIZER") == 0U);
	CHECK(test_count(text, "example.invalid") == 0U || test_count(text, "mailto:") == 0U);
}

/* Adds a turn a service spread, a copy of the master at its own time. */
static void
test_add_turn(
	struct ce_group *group,
	const char *name,
	long long start,
	long long length)
{
	struct ce_event **turns;
	struct ce_event *turn;
	int error;
	int east;

	error = ce_event_copy(group->master, &turn);
	CHECK(error == 0);
	if (error != 0)
		return;
	(void)snprintf(turn->original, sizeof(turn->original), "%s", name);
	turn->start.instant = start;
	turn->end.instant = start + length;

	/* A known zone reads the turn on its own clock. */
	if (turn->start.zone != NULL) {
		ce_zone_clock(turn->start.zone, start, &turn->start.clock, &east);
		ce_zone_clock(turn->end.zone, start + length, &turn->end.clock, &east);
	}
	turns = realloc(group->turns, (group->turn_count + 1U) * sizeof(*turns));
	CHECK(turns != NULL);
	if (turns == NULL) {
		ce_event_free(turn);
		return;
	}
	group->turns = turns;
	group->turns[group->turn_count] = turn;
	group->turn_count++;
}
