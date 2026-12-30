/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the choice between the four configuration files
 * (bootloader/common/boot-choice.c, linked as it is built).
 *
 * The first groups give every row of the two decision tables -- which
 * configuration the loader boots, and which step makes a trial the usual
 * configuration -- one hand-written case each, and the hash and the text of
 * the confirmation mark their known values.
 *
 * The last groups model the volume and cut the power at every point: before,
 * in the middle of and after each write and removal, and once more while the
 * next boot is finishing the work.  A file whose write was cut is either not
 * valid or valid but like nothing that was ever written.  After every cut the
 * loader must choose the old configuration or the new one, whole.
 *
 * Expected values are written out by hand from the rules, not taken from what
 * the code answers.
 *
 * tests/boot-choice-host-test.sh builds and runs it.  The last line is "PASS"
 * or "FAIL".
 */

#include "../bootloader/common/boot-choice.h"

#include <stdio.h>
#include <string.h>

/* Short names for the states of a file, so that a case fits on one line. */
#define ABSENT ZBL_BOOT_FILE_ABSENT
#define UNREADABLE ZBL_BOOT_FILE_UNREADABLE
#define REJECTED ZBL_BOOT_FILE_REJECTED
#define GOOD ZBL_BOOT_FILE_GOOD

/* How many steps a boot may need to finish the confirmation. */
#define STEPS_MAX 10U

/* How many times the power is cut in one history. */
#define CUTS_DEEP 2U

/* How many failing lines are printed before only the count is kept. */
#define PRINTED_FAILURES_MAX 12U

/* What one file of the modelled volume holds. */
enum content {
	CONTENT_NONE = 0,
	CONTENT_OLDER,
	CONTENT_OLD,
	CONTENT_NEW,
	CONTENT_TORN,
	CONTENT_TORN_GOOD
};

/* What the confirmation mark of the modelled volume holds. */
enum mark {
	MARK_NONE = 0,
	MARK_TORN,
	MARK_TORN_GOOD,
	MARK_NEW
};

/* The four files of the modelled volume. */
struct model {
	enum content zedbsd;
	enum content backup;
	enum content trial;
	enum mark mark;
};

/* How many checks ran. */
static unsigned long checks;

/* How many checks failed. */
static unsigned long failures;

/* How many places the power was cut, by how many cuts came before. */
static unsigned long cuts[CUTS_DEEP];

static void expect(int condition, const char *group, const char *what);
static struct zbl_boot_files files_of(enum zbl_boot_file_state zedbsd, enum zbl_boot_file_state backup, enum zbl_boot_file_state trial, enum zbl_boot_file_state mark);
static void expect_choice(const char *what, const struct zbl_boot_files *files, enum zbl_boot_source source, int save_refused, int trial_unused);
static void expect_step(const char *what, const struct zbl_boot_files *files, int booted_trial, int login_reached, enum zbl_boot_confirm_step wanted);
static void test_choose_table(void);
static void test_confirm_table(void);
static void test_hash_and_mark(void);
static void expect_mark_refused(const char *what, const void *bytes, size_t size);
static enum zbl_boot_file_state state_of_content(enum content content);
static int content_same(enum content first, enum content second);
static void model_files(const struct model *model, struct zbl_boot_files *files);
static enum content model_chosen(const struct model *model, enum zbl_boot_source *source);
static int model_apply(struct model *model, enum zbl_boot_confirm_step step);
static void cut_here(const struct model *model, int committed, unsigned depth);
static void run_confirm(struct model model, int committed, int booted_trial, unsigned depth);
static void cut_in_step(const struct model *before, const struct model *after, enum zbl_boot_confirm_step step, int committed, unsigned depth);
static void check_finished(const struct model *model, int committed);
static void test_cuts_while_confirming(void);
static void test_cuts_while_saving(void);
static void test_edited_usual(void);

int
main(void)
{
	unsigned long before;

	/* Runs the rows of the two tables, one case each. */
	test_choose_table();
	test_confirm_table();
	test_hash_and_mark();
	printf("(a)(b) tables, hash and mark: %lu failures\n", failures);

	/* Cuts the power while a trial is made the usual configuration. */
	before = failures;
	test_cuts_while_confirming();
	printf("(c) cuts while confirming: %lu single, %lu double, %lu failures\n", cuts[0], cuts[1], failures - before);

	/* Cuts the power while the loader saves, and edits the usual file badly. */
	before = failures;
	test_cuts_while_saving();
	test_edited_usual();
	printf("(d)(e) cuts while saving and a rejected usual file: %lu failures\n", failures - before);

	/* A single cut must have been tried at twelve places at least. */
	expect(cuts[0] >= 12UL, "(c)", "twelve or more places for one cut");

	printf("%lu checks, %lu failed\n", checks, failures);

	/* Reports the verdict on the last line. */
	if (failures != 0UL) {
		printf("FAIL\n");
		return 1;
	}

	/* Succeeded: every check held. */
	printf("PASS\n");
	return 0;
}

/* Counts one check, and names it when it does not hold. */
static void
expect(
	int condition,
	const char *group,
	const char *what)
{
	/* Counts every check, passing or not. */
	checks++;
	if (condition)
		return;

	/* Prints the first failures; the rest are only counted. */
	failures++;
	if (failures <= PRINTED_FAILURES_MAX)
		printf("FAIL %s: %s\n", group, what);
}

/* Builds the description of a volume with the three comparisons all 0. */
static struct zbl_boot_files
files_of(
	enum zbl_boot_file_state zedbsd,
	enum zbl_boot_file_state backup,
	enum zbl_boot_file_state trial,
	enum zbl_boot_file_state mark)
{
	struct zbl_boot_files files;

	/* Fills the four states; a case sets the comparisons it needs. */
	memset(&files, 0, sizeof(files));
	files.zedbsd = zedbsd;
	files.backup = backup;
	files.trial = trial;
	files.mark = mark;

	/* Returns the description by value. */
	return files;
}

/* Checks all three answers the loader gets for one volume. */
static void
expect_choice(
	const char *what,
	const struct zbl_boot_files *files,
	enum zbl_boot_source source,
	int save_refused,
	int trial_unused)
{
	struct zbl_boot_choice choice;

	/* Starts from garbage, so that an answer left unset is seen. */
	memset(&choice, 0x5a, sizeof(choice));
	zbl_boot_choose(files, &choice);

	/* Compares each answer by itself. */
	expect(choice.source == source, "(a) choose, source", what);
	expect(choice.save_refused == save_refused, "(a) choose, save_refused", what);
	expect(choice.trial_unused == trial_unused, "(a) choose, trial_unused", what);
}

/* Checks the step that follows for one volume. */
static void
expect_step(
	const char *what,
	const struct zbl_boot_files *files,
	int booted_trial,
	int login_reached,
	enum zbl_boot_confirm_step wanted)
{
	enum zbl_boot_confirm_step step;

	/* Asks for the next step and compares it. */
	step = zbl_boot_confirm_next(files, booted_trial, login_reached);
	expect(step == wanted, "(a) next step", what);
}

/* Gives every row of the loader's table a case. */
static void
test_choose_table(void)
{
	struct zbl_boot_files files;

	/* Row 1: a mark that names the trial makes the trial the choice. */
	files = files_of(GOOD, GOOD, GOOD, GOOD);
	files.mark_names_trial = 1;
	expect_choice("row 1: confirmed trial", &files, ZBL_BOOT_SOURCE_TRIAL, 1, 0);

	/* Row 1 holds while the usual file is half written. */
	files = files_of(REJECTED, GOOD, GOOD, GOOD);
	files.mark_names_trial = 1;
	expect_choice("row 1: confirmed trial, usual file torn", &files, ZBL_BOOT_SOURCE_TRIAL, 1, 0);

	/* A mark that names something else does not choose the trial. */
	files = files_of(GOOD, GOOD, GOOD, GOOD);
	expect_choice("row 1: mark names something else", &files, ZBL_BOOT_SOURCE_ZEDBSD, 0, 1);

	/* Row 2: a good mark and a trial the medium cannot give back. */
	files = files_of(GOOD, GOOD, UNREADABLE, GOOD);
	expect_choice("row 2: mark good, trial unreadable", &files, ZBL_BOOT_SOURCE_BACKUP, 1, 0);

	/* Row 2: an unreadable mark, a trial unlike the usual file. */
	files = files_of(GOOD, GOOD, GOOD, UNREADABLE);
	expect_choice("row 2: mark unreadable, trial differs", &files, ZBL_BOOT_SOURCE_BACKUP, 1, 1);

	/* Row 2: an unreadable mark and an unreadable trial. */
	files = files_of(GOOD, GOOD, UNREADABLE, UNREADABLE);
	expect_choice("row 2: mark and trial unreadable", &files, ZBL_BOOT_SOURCE_BACKUP, 1, 0);

	/* Row 2: an unreadable mark and a trial that is not valid. */
	files = files_of(GOOD, GOOD, REJECTED, UNREADABLE);
	expect_choice("row 2: mark unreadable, trial rejected", &files, ZBL_BOOT_SOURCE_BACKUP, 1, 0);

	/* Not doubtful: there is no trial the copy could have come from. */
	files = files_of(GOOD, GOOD, ABSENT, UNREADABLE);
	expect_choice("mark unreadable, no trial", &files, ZBL_BOOT_SOURCE_ZEDBSD, 1, 0);

	/* Not doubtful: the usual file already is the trial. */
	files = files_of(GOOD, GOOD, GOOD, UNREADABLE);
	files.zedbsd_is_trial = 1;
	expect_choice("mark unreadable, copy finished", &files, ZBL_BOOT_SOURCE_ZEDBSD, 1, 0);

	/* Not doubtful: without a mark the usual file is never half written. */
	files = files_of(GOOD, GOOD, UNREADABLE, ABSENT);
	expect_choice("no mark, trial unreadable", &files, ZBL_BOOT_SOURCE_ZEDBSD, 0, 0);

	/* Doubtful with no backup to take: the usual file is what is left. */
	files = files_of(GOOD, REJECTED, UNREADABLE, GOOD);
	expect_choice("doubtful, backup rejected", &files, ZBL_BOOT_SOURCE_ZEDBSD, 1, 0);
	files = files_of(GOOD, ABSENT, GOOD, UNREADABLE);
	expect_choice("doubtful, no backup", &files, ZBL_BOOT_SOURCE_ZEDBSD, 1, 1);

	/* Row 3: the usual file, with a trial that was never confirmed. */
	files = files_of(GOOD, GOOD, GOOD, ABSENT);
	expect_choice("row 3: unconfirmed trial", &files, ZBL_BOOT_SOURCE_ZEDBSD, 0, 1);

	/* Row 3: a torn mark confirms nothing. */
	files = files_of(GOOD, GOOD, GOOD, REJECTED);
	expect_choice("row 3: torn mark", &files, ZBL_BOOT_SOURCE_ZEDBSD, 0, 1);

	/* Row 3: a trial equal to the usual file is not reported as unused. */
	files = files_of(GOOD, GOOD, GOOD, ABSENT);
	files.zedbsd_is_trial = 1;
	expect_choice("row 3: trial equal to the usual file", &files, ZBL_BOOT_SOURCE_ZEDBSD, 0, 0);

	/* Row 3: nothing but the usual file. */
	files = files_of(GOOD, ABSENT, ABSENT, ABSENT);
	expect_choice("row 3: only the usual file", &files, ZBL_BOOT_SOURCE_ZEDBSD, 0, 0);

	/* Row 4: the backup stands in for a usual file that is missing or bad. */
	files = files_of(REJECTED, GOOD, ABSENT, ABSENT);
	expect_choice("row 4: usual file rejected", &files, ZBL_BOOT_SOURCE_BACKUP, 0, 0);
	files = files_of(ABSENT, GOOD, ABSENT, ABSENT);
	expect_choice("row 4: no usual file", &files, ZBL_BOOT_SOURCE_BACKUP, 0, 0);
	files = files_of(UNREADABLE, GOOD, ABSENT, ABSENT);
	expect_choice("row 4: usual file unreadable", &files, ZBL_BOOT_SOURCE_BACKUP, 0, 0);

	/* Row 5: there is nothing to boot from. */
	files = files_of(ABSENT, ABSENT, ABSENT, ABSENT);
	expect_choice("row 5: empty volume", &files, ZBL_BOOT_SOURCE_NONE, 0, 0);
	files = files_of(REJECTED, UNREADABLE, ABSENT, ABSENT);
	expect_choice("row 5: nothing valid", &files, ZBL_BOOT_SOURCE_NONE, 0, 0);
}

/* Gives every row of the next-step table a case. */
static void
test_confirm_table(void)
{
	struct zbl_boot_files files;

	/* Row 1: an unreadable usual file, trial or mark stops everything. */
	files = files_of(UNREADABLE, GOOD, GOOD, ABSENT);
	expect_step("row 1: usual file unreadable", &files, 1, 1, ZBL_BOOT_CONFIRM_STOP);
	files = files_of(GOOD, GOOD, UNREADABLE, ABSENT);
	expect_step("row 1: trial unreadable", &files, 1, 1, ZBL_BOOT_CONFIRM_STOP);
	files = files_of(GOOD, GOOD, GOOD, UNREADABLE);
	expect_step("row 1: mark unreadable", &files, 1, 1, ZBL_BOOT_CONFIRM_STOP);

	/* Row 2: a confirmed trial is copied without waiting for the login. */
	files = files_of(GOOD, GOOD, GOOD, GOOD);
	files.mark_names_trial = 1;
	expect_step("row 2: usual file differs", &files, 0, 0, ZBL_BOOT_CONFIRM_COPY_TRIAL);
	files = files_of(REJECTED, GOOD, GOOD, GOOD);
	files.mark_names_trial = 1;
	expect_step("row 2: usual file torn", &files, 0, 1, ZBL_BOOT_CONFIRM_COPY_TRIAL);
	files = files_of(ABSENT, GOOD, GOOD, GOOD);
	files.mark_names_trial = 1;
	expect_step("row 2: no usual file", &files, 0, 1, ZBL_BOOT_CONFIRM_COPY_TRIAL);
	files = files_of(GOOD, UNREADABLE, GOOD, GOOD);
	files.mark_names_trial = 1;
	expect_step("row 2: unreadable backup is not needed", &files, 0, 1, ZBL_BOOT_CONFIRM_COPY_TRIAL);

	/* Row 3: the copy is done, so the mark goes. */
	files = files_of(GOOD, GOOD, GOOD, GOOD);
	files.mark_names_trial = 1;
	files.zedbsd_is_trial = 1;
	expect_step("row 3: copy done", &files, 0, 0, ZBL_BOOT_CONFIRM_REMOVE_MARK);
	files.backup = UNREADABLE;
	expect_step("row 3: unreadable backup is not needed", &files, 0, 1, ZBL_BOOT_CONFIRM_REMOVE_MARK);

	/* Row 4: a mark that confirms nothing is removed. */
	files = files_of(GOOD, GOOD, GOOD, REJECTED);
	expect_step("row 4: torn mark", &files, 1, 0, ZBL_BOOT_CONFIRM_REMOVE_MARK);
	files = files_of(GOOD, GOOD, GOOD, GOOD);
	expect_step("row 4: mark names something else", &files, 1, 1, ZBL_BOOT_CONFIRM_REMOVE_MARK);
	files = files_of(GOOD, GOOD, ABSENT, GOOD);
	expect_step("row 4: mark without a trial", &files, 1, 1, ZBL_BOOT_CONFIRM_REMOVE_MARK);

	/* Row 5: with no trial there is nothing to do. */
	files = files_of(GOOD, GOOD, ABSENT, ABSENT);
	expect_step("row 5: no trial", &files, 0, 0, ZBL_BOOT_CONFIRM_DONE);

	/*
	 * Row 6: a trial that already is the usual file is removed.  The backup
	 * differs on purpose: a copy to it here would lose the previous settings.
	 */
	files = files_of(GOOD, GOOD, GOOD, ABSENT);
	files.zedbsd_is_trial = 1;
	expect_step("row 6: after its own boot", &files, 1, 1, ZBL_BOOT_CONFIRM_REMOVE_TRIAL);
	expect_step("row 6: before the login", &files, 0, 0, ZBL_BOOT_CONFIRM_REMOVE_TRIAL);
	expect_step("row 6: after another boot", &files, 0, 1, ZBL_BOOT_CONFIRM_REMOVE_TRIAL);

	/* Row 7: a trial waits for the login. */
	files = files_of(GOOD, GOOD, GOOD, ABSENT);
	expect_step("row 7: trial before the login", &files, 1, 0, ZBL_BOOT_CONFIRM_WAIT);
	expect_step("row 7: another boot before the login", &files, 0, 0, ZBL_BOOT_CONFIRM_WAIT);

	/* Row 8: a trial that is bad, or was not booted, is thrown away. */
	files = files_of(GOOD, GOOD, REJECTED, ABSENT);
	expect_step("row 8: trial rejected", &files, 1, 1, ZBL_BOOT_CONFIRM_DISCARD_TRIAL);
	files = files_of(GOOD, GOOD, GOOD, ABSENT);
	expect_step("row 8: this boot is not the trial's", &files, 0, 1, ZBL_BOOT_CONFIRM_DISCARD_TRIAL);

	/* Row 9: the backup cannot be read, so it is not overwritten. */
	files = files_of(GOOD, UNREADABLE, GOOD, ABSENT);
	expect_step("row 9: backup unreadable", &files, 1, 1, ZBL_BOOT_CONFIRM_STOP);

	/* Row 10: the usual file is kept in the backup first. */
	files = files_of(GOOD, ABSENT, GOOD, ABSENT);
	expect_step("row 10: no backup", &files, 1, 1, ZBL_BOOT_CONFIRM_COPY_BACKUP);
	files = files_of(GOOD, REJECTED, GOOD, ABSENT);
	expect_step("row 10: backup torn", &files, 1, 1, ZBL_BOOT_CONFIRM_COPY_BACKUP);
	files = files_of(GOOD, GOOD, GOOD, ABSENT);
	expect_step("row 10: backup older", &files, 1, 1, ZBL_BOOT_CONFIRM_COPY_BACKUP);

	/* Row 11: with the usual file backed up, the trial is confirmed. */
	files = files_of(GOOD, GOOD, GOOD, ABSENT);
	files.backup_is_zedbsd = 1;
	expect_step("row 11: backed up", &files, 1, 1, ZBL_BOOT_CONFIRM_WRITE_MARK);

	/* Row 11: a usual file that is not valid is not copied to the backup. */
	files = files_of(REJECTED, GOOD, GOOD, ABSENT);
	expect_step("row 11: usual file rejected", &files, 1, 1, ZBL_BOOT_CONFIRM_WRITE_MARK);
	files = files_of(REJECTED, UNREADABLE, GOOD, ABSENT);
	expect_step("row 11: usual file rejected, backup unreadable", &files, 1, 1, ZBL_BOOT_CONFIRM_WRITE_MARK);
	files = files_of(ABSENT, ABSENT, GOOD, ABSENT);
	expect_step("row 11: no usual file", &files, 1, 1, ZBL_BOOT_CONFIRM_WRITE_MARK);
}

/* Checks that one text is not taken for a mark and leaves the hash alone. */
static void
expect_mark_refused(
	const char *what,
	const void *bytes,
	size_t size)
{
	uint64_t hash;
	int taken;

	/* A recognisable value shows whether the parser wrote anything. */
	hash = 0x1122334455667788ULL;
	taken = zbl_boot_mark_parse(bytes, size, &hash);

	expect(taken == 0, "(b) mark refused", what);
	expect(hash == 0x1122334455667788ULL, "(b) mark refused, hash unchanged", what);
}

/* Checks the known FNV-1a values and the forms of the mark's text. */
static void
test_hash_and_mark(void)
{
	char text[ZBL_BOOT_MARK_LENGTH + 1U];
	uint64_t hash;
	int taken;

	/* The published FNV-1a 64-bit values of the empty input and of "a". */
	hash = zbl_boot_hash("", 0U);
	expect(hash == 0xcbf29ce484222325ULL, "(b) hash", "empty input");
	hash = zbl_boot_hash("a", 1U);
	expect(hash == 0xaf63dc4c8601ec8cULL, "(b) hash", "one byte");

	/* Sixteen lowercase digits, the leading zero kept, then the newline. */
	memset(text, '#', sizeof(text));
	zbl_boot_mark_text(0x0123456789abcdefULL, text);
	expect(memcmp(text, "0123456789abcdef\n", ZBL_BOOT_MARK_LENGTH) == 0, "(b) mark text", "digits and newline");
	expect(text[ZBL_BOOT_MARK_LENGTH] == '#', "(b) mark text", "nothing written past the newline");

	/* The text comes back as the same hash, with and without its newline. */
	hash = 0U;
	taken = zbl_boot_mark_parse("0123456789abcdef\n", 17U, &hash);
	expect(taken == 1, "(b) mark parse", "17 bytes taken");
	expect(hash == 0x0123456789abcdefULL, "(b) mark parse", "17 bytes value");
	hash = 0U;
	taken = zbl_boot_mark_parse("fedcba9876543210", 16U, &hash);
	expect(taken == 1, "(b) mark parse", "16 bytes taken");
	expect(hash == 0xfedcba9876543210ULL, "(b) mark parse", "16 bytes value");

	/* Every other form is a torn mark. */
	expect_mark_refused("empty", "", 0U);
	expect_mark_refused("15 digits", "0123456789abcde", 15U);
	expect_mark_refused("15 digits and a newline", "0123456789abcde\n", 16U);
	expect_mark_refused("uppercase", "0123456789ABCDEF\n", 17U);
	expect_mark_refused("uppercase in the last digit", "0123456789abcdeF", 16U);
	expect_mark_refused("not a digit", "01234567g9abcdef\n", 17U);
	expect_mark_refused("17th byte is not a newline", "0123456789abcdef0", 17U);
	expect_mark_refused("18 bytes", "0123456789abcdef\n\n", 18U);
}

/* Reports what a file of the model looks like to the loader. */
static enum zbl_boot_file_state
state_of_content(
	enum content content)
{
	/* A file that was never written is not there. */
	if (content == CONTENT_NONE)
		return ABSENT;

	/* A cut write can leave a file the grammar refuses. */
	if (content == CONTENT_TORN)
		return REJECTED;

	/* Every other content, the accidentally valid one too, passes. */
	return GOOD;
}

/* Reports whether two files of the model hold the same valid text. */
static int
content_same(
	enum content first,
	enum content second)
{
	enum zbl_boot_file_state state;

	/* Only two valid files are ever compared. */
	state = state_of_content(first);
	if (state != GOOD)
		return 0;

	/* What a cut write left is like nothing else. */
	if (first == CONTENT_TORN_GOOD)
		return 0;

	/* The valid contents are told apart by their names in the model. */
	if (first != second)
		return 0;

	/* Succeeded: the two files hold one text. */
	return 1;
}

/* Describes the modelled volume the way the caller of the code would. */
static void
model_files(
	const struct model *model,
	struct zbl_boot_files *files)
{
	/* The state of each configuration file. */
	memset(files, 0, sizeof(*files));
	files->zedbsd = state_of_content(model->zedbsd);
	files->backup = state_of_content(model->backup);
	files->trial = state_of_content(model->trial);

	/* The mark: a cut write can leave one that parses and names nothing. */
	if (model->mark == MARK_NONE) {
		files->mark = ABSENT;
	} else if (model->mark == MARK_TORN) {
		files->mark = REJECTED;
	} else {
		files->mark = GOOD;
	}

	/* The three comparisons, each only between files that are both valid. */
	if (model->mark == MARK_NEW && model->trial == CONTENT_NEW)
		files->mark_names_trial = 1;
	files->zedbsd_is_trial = content_same(model->zedbsd, model->trial);
	files->backup_is_zedbsd = content_same(model->backup, model->zedbsd);
}

/* Reports the content the loader boots from the modelled volume. */
static enum content
model_chosen(
	const struct model *model,
	enum zbl_boot_source *source)
{
	struct zbl_boot_files files;
	struct zbl_boot_choice choice;
	enum content chosen;

	/* Asks the loader's question about the volume. */
	model_files(model, &files);
	zbl_boot_choose(&files, &choice);
	*source = choice.source;

	/* Looks up what the chosen file holds; with no choice it is nothing. */
	chosen = CONTENT_NONE;
	if (choice.source == ZBL_BOOT_SOURCE_TRIAL) {
		chosen = model->trial;
	} else if (choice.source == ZBL_BOOT_SOURCE_ZEDBSD) {
		chosen = model->zedbsd;
	} else if (choice.source == ZBL_BOOT_SOURCE_BACKUP) {
		chosen = model->backup;
	}

	/* Returns the content the loader would boot. */
	return chosen;
}

/* Carries out one whole step on the model; 0 for an answer that is no step. */
static int
model_apply(
	struct model *model,
	enum zbl_boot_confirm_step step)
{
	/* Writes or removes the file the step names. */
	switch (step) {
	case ZBL_BOOT_CONFIRM_COPY_BACKUP:
		model->backup = model->zedbsd;
		return 1;
	case ZBL_BOOT_CONFIRM_WRITE_MARK:
		model->mark = MARK_NEW;
		return 1;
	case ZBL_BOOT_CONFIRM_COPY_TRIAL:
		model->zedbsd = model->trial;
		return 1;
	case ZBL_BOOT_CONFIRM_REMOVE_MARK:
		model->mark = MARK_NONE;
		return 1;
	case ZBL_BOOT_CONFIRM_REMOVE_TRIAL:
	case ZBL_BOOT_CONFIRM_DISCARD_TRIAL:
		model->trial = CONTENT_NONE;
		return 1;
	default:
		break;
	}

	/* DONE, STOP and WAIT change nothing. */
	return 0;
}

/*
 * Cuts the power with the volume as it is: the loader of the next boot must
 * choose the old or the new configuration, and that boot must finish the work.
 */
static void
cut_here(
	const struct model *model,
	int committed,
	unsigned depth)
{
	enum zbl_boot_source source;
	enum content chosen;
	enum content wanted;

	/* Counts the place by how many cuts came before it. */
	cuts[CUTS_DEEP - depth]++;

	/* The mark written whole is the moment the new settings win. */
	wanted = CONTENT_OLD;
	if (committed)
		wanted = CONTENT_NEW;
	chosen = model_chosen(model, &source);
	expect(chosen == wanted, "(c)", "the choice after a cut is the old or the new configuration");

	/* The next boot is never the trial's own boot, and it reaches the login. */
	run_confirm(*model, committed, 0, depth - 1U);
}

/* Cuts the power before, in the middle of and after one step. */
static void
cut_in_step(
	const struct model *before,
	const struct model *after,
	enum zbl_boot_confirm_step step,
	int committed,
	unsigned depth)
{
	struct model middle;
	int committed_after;

	/* Before the step began. */
	cut_here(before, committed, depth);

	/* In the middle of the step, in each of the two ways it can be left. */
	middle = *before;
	switch (step) {
	case ZBL_BOOT_CONFIRM_COPY_BACKUP:
		middle.backup = CONTENT_TORN;
		cut_here(&middle, committed, depth);
		middle.backup = CONTENT_TORN_GOOD;
		cut_here(&middle, committed, depth);
		break;
	case ZBL_BOOT_CONFIRM_WRITE_MARK:
		middle.mark = MARK_TORN;
		cut_here(&middle, committed, depth);
		middle.mark = MARK_TORN_GOOD;
		cut_here(&middle, committed, depth);
		break;
	case ZBL_BOOT_CONFIRM_COPY_TRIAL:
		middle.zedbsd = CONTENT_TORN;
		cut_here(&middle, committed, depth);
		middle.zedbsd = CONTENT_TORN_GOOD;
		cut_here(&middle, committed, depth);
		break;
	default:
		/* A removal is either not yet done or done. */
		cut_here(before, committed, depth);
		cut_here(after, committed, depth);
		break;
	}

	/* After the step ended. */
	committed_after = committed;
	if (step == ZBL_BOOT_CONFIRM_WRITE_MARK)
		committed_after = 1;
	cut_here(after, committed_after, depth);
}

/* Checks the volume once a boot has nothing left to do. */
static void
check_finished(
	const struct model *model,
	int committed)
{
	enum zbl_boot_source source;
	enum content chosen;

	/* The trial and the mark are gone. */
	expect(model->trial == CONTENT_NONE, "(c)", "no trial is left at the end");
	expect(model->mark == MARK_NONE, "(c)", "no mark is left at the end");
	chosen = model_chosen(model, &source);

	/* After the commit: the new settings in use, the previous ones kept. */
	if (committed) {
		expect(model->zedbsd == CONTENT_NEW, "(c)", "the usual file is the new one at the end");
		expect(model->backup == CONTENT_OLD, "(c)", "the backup is the old one at the end");
		expect(chosen == CONTENT_NEW, "(c)", "the choice at the end is the new configuration");
		return;
	}

	/* Without the commit: the old settings, whatever the backup became. */
	expect(model->zedbsd == CONTENT_OLD, "(c)", "the usual file is still the old one");
	expect(model->backup == CONTENT_OLDER ||
	       model->backup == CONTENT_OLD ||
	       model->backup == CONTENT_TORN ||
	       model->backup == CONTENT_TORN_GOOD,
	       "(c)", "the backup never holds the unconfirmed settings");
	expect(source == ZBL_BOOT_SOURCE_ZEDBSD, "(c)", "the choice at the end is the usual file");
}

/*
 * Runs the confirmation of one boot to its end, cutting the power at every
 * point of every step while depth cuts are still to be made.
 */
static void
run_confirm(
	struct model model,
	int committed,
	int booted_trial,
	unsigned depth)
{
	struct zbl_boot_files files;
	struct model after;
	enum zbl_boot_confirm_step step;
	unsigned steps;
	int applied;

	/* Takes one step at a time until the boot has nothing left to do. */
	for (steps = 0U; steps <= STEPS_MAX; steps++) {
		/* Asks for the next step of a boot that reached the login. */
		model_files(&model, &files);
		step = zbl_boot_confirm_next(&files, booted_trial, 1);
		if (step == ZBL_BOOT_CONFIRM_DONE) {
			check_finished(&model, committed);
			return;
		}

		/* Nothing in the model is unreadable and the login was reached. */
		after = model;
		applied = model_apply(&after, step);
		if (!applied) {
			expect(0, "(c)", "a boot that reached the login is told to stop or wait");
			return;
		}

		/* Cuts the power around this step. */
		if (depth != 0U)
			cut_in_step(&model, &after, step, committed, depth);

		/* Carries the step out and goes on. */
		if (step == ZBL_BOOT_CONFIRM_WRITE_MARK)
			committed = 1;
		model = after;
	}

	/* A boot needs ten steps at most. */
	expect(0, "(c)", "the confirmation ends within ten steps");
}

/* Cuts the power everywhere while the trial's own boot confirms it. */
static void
test_cuts_while_confirming(void)
{
	struct model start;

	/* The loader has saved the new settings and booted them to the login. */
	start.zedbsd = CONTENT_OLD;
	start.backup = CONTENT_OLDER;
	start.trial = CONTENT_NEW;
	start.mark = MARK_NONE;
	run_confirm(start, 0, 1, CUTS_DEEP);
}

/* A cut while the loader writes the trial leaves the old settings chosen. */
static void
test_cuts_while_saving(void)
{
	static const enum content trials[] = { CONTENT_NONE, CONTENT_TORN, CONTENT_TORN_GOOD, CONTENT_NEW };
	struct model model;
	enum zbl_boot_source source;
	enum content chosen;
	size_t index;

	/* Tries each state the trial can be left in. */
	for (index = 0U; index < sizeof(trials) / sizeof(trials[0]); index++) {
		model.zedbsd = CONTENT_OLD;
		model.backup = CONTENT_OLDER;
		model.trial = trials[index];
		model.mark = MARK_NONE;
		chosen = model_chosen(&model, &source);
		expect(chosen == CONTENT_OLD, "(d)", "a cut while saving keeps the old settings");
	}
}

/* A usual file a person broke is not booted and not repaired. */
static void
test_edited_usual(void)
{
	struct zbl_boot_files files;
	struct model model;
	enum zbl_boot_source source;
	enum content chosen;
	enum zbl_boot_confirm_step step;

	model.zedbsd = CONTENT_TORN;
	model.backup = CONTENT_OLD;
	model.trial = CONTENT_NONE;
	model.mark = MARK_NONE;
	chosen = model_chosen(&model, &source);
	expect(source == ZBL_BOOT_SOURCE_BACKUP, "(e)", "the backup is chosen");
	expect(chosen == CONTENT_OLD, "(e)", "the backup's settings are booted");

	/* The confirmation leaves the broken file as it is. */
	model_files(&model, &files);
	step = zbl_boot_confirm_next(&files, 0, 1);
	expect(step == ZBL_BOOT_CONFIRM_DONE, "(e)", "there is nothing to do");
}
