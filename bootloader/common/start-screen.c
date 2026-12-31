/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Making the rows of the loader's first screen from what was read of the
 * machine.  Nothing here calls the firmware or a C library.
 */

#include "start-screen.h"

/* The row of what is started, when there is no notice. */
#define START_BOOT_ROW		(ZBL_START_BANNER + 5U)

/* The rows a notice and the boot line take at most. */
#define START_WRAP_ROWS		2U

/* The bytes of a line while it is worded: more than two rows of the screen. */
#define START_LINE_SIZE		((ZBL_TEXT_COLUMNS * START_WRAP_ROWS) + 16U)

/* A line being worded into a buffer, cut at its size. */
struct start_line {
	char *text;
	size_t size;
	size_t length;
};

/* The indent of the banner's lines, which leaves room for the mark. */
static const char start_indent[] = "        ";

/* The hint of the keys. */
static const char start_hint[] = "Return: start now    Control-C: command line";

/* The names of the parameter words that are not shown: the device already names the volume. */
static const char *const start_hidden_names[] = { "boot0", "rootpart" };

static void start_line_begin(struct start_line *line, char *text, size_t size);
static void start_line_put(struct start_line *line, const char *text);
static void start_line_put_character(struct start_line *line, char character);
static void start_line_put_number(struct start_line *line, uint64_t number);
static void start_line_put_byte(struct start_line *line, uint8_t byte);
static int start_has_text(const char *text);
static size_t start_length(const char *text);
static char start_lower(char character);
static int start_begins_with_word(const char *text, const char *word);
static int start_hidden_word(const char *word, size_t length);
static void start_row_set(struct zbl_start_screen *screen, unsigned row, const char *text, size_t length, unsigned columns);
static int start_machine_line(char *text, size_t size, const struct zbl_start_facts *facts);
static void start_memory_line(char *text, size_t size, const struct zbl_start_facts *facts);
static void start_ethernet_line(char *text, size_t size, const uint8_t *address);
static unsigned start_wrap_notice(struct zbl_start_screen *screen, unsigned row, const char *text, unsigned columns);
static unsigned start_wrap_boot(struct zbl_start_screen *screen, unsigned row, const char *text, unsigned columns);
static int start_mark_length(const char *text);

/*
 * Makes the rows of the first screen.  The banner begins at its row and the
 * lines of it that have nothing to say are left out; what is started stands
 * two empty rows after the banner's place, below any notice.  Without a
 * device only the banner and the empty rows are made.
 */
void
zbl_start_screen_make(
	struct zbl_start_screen *screen,
	const struct zbl_start_facts *facts,
	unsigned columns)
{
	char text[START_LINE_SIZE];
	unsigned row;
	unsigned index;
	unsigned column;
	int present;

	/* Never more columns than a row holds. */
	if (columns > ZBL_TEXT_COLUMNS)
		columns = ZBL_TEXT_COLUMNS;

	/* Every row is empty until something is written on it. */
	for (row = 0U; row < ZBL_START_ROWS; row++) {
		for (column = 0U; column <= ZBL_TEXT_COLUMNS; column++)
			screen->lines[row][column] = '\0';
	}

	/* The machine, where anything of it is known. */
	row = ZBL_START_BANNER;
	present = start_machine_line(text, sizeof(text), facts);
	if (present) {
		start_row_set(screen, row, text, start_length(text), columns);
		row++;
	}

	/* The loader and the memory. */
	start_memory_line(text, sizeof(text), facts);
	start_row_set(screen, row, text, start_length(text), columns);
	row++;

	/* The network interface's address, where there is one. */
	if (facts->ethernet != NULL) {
		start_ethernet_line(text, sizeof(text), facts->ethernet);
		start_row_set(screen, row, text, start_length(text), columns);
	}

	/* Without a device only the banner is shown. */
	row = START_BOOT_ROW;
	present = start_has_text(facts->device);
	if (!present) {
		screen->count = row;
		return;
	}

	/* Each notice, and an empty row after the last one. */
	for (index = 0U; index < 2U; index++) {
		present = start_has_text(facts->notices[index]);
		if (present)
			row = start_wrap_notice(screen, row, facts->notices[index], columns);
	}
	if (row != START_BOOT_ROW)
		row++;

	/* What is started. */
	zbl_start_boot_line(text, sizeof(text), facts->device, facts->file, facts->args);
	row = start_wrap_boot(screen, row, text, columns);

	/* An empty row, the hint of the keys and the row of the dots. */
	row++;
	start_row_set(screen, row, start_hint, start_length(start_hint), columns);
	row++;
	screen->count = row + 1U;
}

/*
 * Words what is started.  The words of the parameters that name the volumes
 * are left out, and the others are separated by one space.
 */
void
zbl_start_boot_line(
	char *line,
	size_t size,
	const char *device,
	const char *file,
	const char *args)
{
	struct start_line words;
	const char *next;
	size_t length;
	size_t index;
	int hidden;

	/* The fixed words around the device and the file. */
	start_line_begin(&words, line, size);
	start_line_put(&words, "Boot device: ");
	start_line_put(&words, device);
	start_line_put(&words, "  File and args: ");
	start_line_put(&words, file);

	/* Each word of the parameters that is shown. */
	next = args;
	while (next != NULL && *next != '\0') {
		/* The spaces before a word. */
		if (*next == ' ') {
			next++;
			continue;
		}

		/* The word ends at a space or at the end. */
		length = 0U;
		while (next[length] != '\0' && next[length] != ' ')
			length++;

		/* A word that names a volume is not shown. */
		hidden = start_hidden_word(next, length);
		if (!hidden) {
			if (words.length != 0U && words.text[words.length - 1U] != ' ')
				start_line_put_character(&words, ' ');
			for (index = 0U; index < length; index++)
				start_line_put_character(&words, next[index]);
		}
		next += length;
	}

	/* No space is left at the end when nothing followed the fixed words. */
	while (words.length != 0U && words.text[words.length - 1U] == ' ') {
		words.length--;
		words.text[words.length] = '\0';
	}
}

/*
 * Shortens a processor's name in place: the marks of trade are taken out, the
 * clock after " @ " is cut, spaces in a row become one and a last " CPU" is
 * dropped.
 */
void
zbl_start_cpu_shorten(
	char *name)
{
	size_t read;
	size_t write;
	int mark;

	/* The marks of trade. */
	read = 0U;
	write = 0U;
	while (name[read] != '\0') {
		mark = start_mark_length(name + read);
		if (mark != 0) {
			read += (size_t)mark;
			continue;
		}
		name[write] = name[read];
		write++;
		read++;
	}
	name[write] = '\0';

	/* Everything from the clock on. */
	for (read = 0U; name[read] != '\0'; read++) {
		if (name[read] == ' ' && name[read + 1U] == '@' && name[read + 2U] == ' ') {
			name[read] = '\0';
			break;
		}
	}

	/* One space between words and none at either end. */
	write = 0U;
	for (read = 0U; name[read] != '\0'; read++) {
		if (name[read] == ' ' && (write == 0U || name[write - 1U] == ' '))
			continue;
		name[write] = name[read];
		write++;
	}
	if (write != 0U && name[write - 1U] == ' ')
		write--;
	name[write] = '\0';

	/* The word every name ends with says nothing. */
	if (write >= 4U &&
	    name[write - 4U] == ' ' &&
	    name[write - 3U] == 'C' &&
	    name[write - 2U] == 'P' &&
	    name[write - 1U] == 'U')
		name[write - 4U] = '\0';
}

/* Starts an empty line in a buffer. */
static void
start_line_begin(
	struct start_line *line,
	char *text,
	size_t size)
{
	/* A buffer of no size holds not even the end of a text. */
	line->text = text;
	line->size = size;
	line->length = 0U;
	if (size != 0U)
		text[0] = '\0';
}

/* Appends a text; a NULL text is empty. */
static void
start_line_put(
	struct start_line *line,
	const char *text)
{
	size_t index;

	/* Each character, as far as it fits. */
	if (text == NULL)
		return;
	for (index = 0U; text[index] != '\0'; index++)
		start_line_put_character(line, text[index]);
}

/* Appends one character where the buffer still has room for it and the end. */
static void
start_line_put_character(
	struct start_line *line,
	char character)
{
	/* Past the size the rest is dropped. */
	if (line->length + 1U >= line->size)
		return;
	line->text[line->length] = character;
	line->length++;
	line->text[line->length] = '\0';
}

/* Appends a number in decimal. */
static void
start_line_put_number(
	struct start_line *line,
	uint64_t number)
{
	char digits[20];
	unsigned count;

	/* The digits from the last to the first. */
	count = 0U;
	do {
		digits[count] = (char)('0' + (char)(number % 10U));
		number /= 10U;
		count++;
	} while (number != 0U);
	while (count != 0U) {
		count--;
		start_line_put_character(line, digits[count]);
	}
}

/* Appends a byte in lower-case hexadecimal without a leading zero. */
static void
start_line_put_byte(
	struct start_line *line,
	uint8_t byte)
{
	static const char digits[] = "0123456789abcdef";

	/* The high digit only where it is not zero. */
	if ((byte >> 4) != 0U)
		start_line_put_character(line, digits[byte >> 4]);
	start_line_put_character(line, digits[byte & 0x0fU]);
}

/* Reports whether a text is there and not empty. */
static int
start_has_text(
	const char *text)
{
	/* Neither NULL nor empty. */
	if (text == NULL || text[0] == '\0')
		return 0;

	/* Succeeded: there is something to say. */
	return 1;
}

/* Reports the length of a text. */
static size_t
start_length(
	const char *text)
{
	size_t length;

	/* Counts up to the end. */
	length = 0U;
	while (text[length] != '\0')
		length++;

	/* Succeeded: the characters counted. */
	return length;
}

/* Reports the lower case of an ASCII letter and any other character as it is. */
static char
start_lower(
	char character)
{
	/* Only the capital letters change. */
	if (character >= 'A' && character <= 'Z')
		return (char)(character - 'A' + 'a');

	/* Succeeded: the character has no other case. */
	return character;
}

/* Reports whether a text begins with a word, whatever the letters' case. */
static int
start_begins_with_word(
	const char *text,
	const char *word)
{
	size_t index;
	char left;
	char right;

	/* Every character of the word. */
	for (index = 0U; word[index] != '\0'; index++) {
		left = start_lower(text[index]);
		right = start_lower(word[index]);
		if (left != right)
			return 0;
	}

	/* The word must end where the text has a space or ends. */
	if (text[index] != '\0' && text[index] != ' ')
		return 0;

	/* Succeeded: the text begins with the word. */
	return 1;
}

/* Reports whether a parameter word's name is one that is not shown. */
static int
start_hidden_word(
	const char *word,
	size_t length)
{
	const char *name;
	size_t name_length;
	size_t index;
	unsigned entry;

	/* The name is what stands before the first equals sign, or the whole word. */
	name_length = 0U;
	while (name_length < length && word[name_length] != '=')
		name_length++;

	/* Each name that is not shown. */
	for (entry = 0U; entry < sizeof(start_hidden_names) / sizeof(start_hidden_names[0]); entry++) {
		name = start_hidden_names[entry];
		for (index = 0U; index < name_length && name[index] == word[index]; index++)
			continue;
		if (index == name_length && name[index] == '\0')
			return 1;
	}

	/* Succeeded: the word is shown. */
	return 0;
}

/* Writes a row from a text, cut at the columns. */
static void
start_row_set(
	struct zbl_start_screen *screen,
	unsigned row,
	const char *text,
	size_t length,
	unsigned columns)
{
	size_t index;

	/* No more than the columns of the screen. */
	for (index = 0U; index < length && index < columns; index++)
		screen->lines[row][index] = text[index];
	screen->lines[row][index] = '\0';
}

/* Words the line of the machine; reports 0 when nothing of it is known. */
static int
start_machine_line(
	char *text,
	size_t size,
	const struct zbl_start_facts *facts)
{
	struct start_line line;
	int has_maker;
	int has_product;
	int has_cpu;
	int repeated;

	/* What is there to say. */
	has_maker = start_has_text(facts->maker);
	has_product = start_has_text(facts->product);
	has_cpu = start_has_text(facts->cpu);
	if (!has_maker && !has_product && !has_cpu)
		return 0;

	/* A product that already names the maker does not get it twice. */
	repeated = 0;
	if (has_maker && has_product)
		repeated = start_begins_with_word(facts->product, facts->maker);

	/* The maker and the product. */
	start_line_begin(&line, text, size);
	start_line_put(&line, start_indent);
	if (has_maker && !repeated)
		start_line_put(&line, facts->maker);
	if (has_product) {
		if (has_maker && !repeated)
			start_line_put_character(&line, ' ');
		start_line_put(&line, facts->product);
	}

	/* The processor, in parentheses after the machine it is in. */
	if (has_cpu) {
		if (has_maker || has_product) {
			start_line_put(&line, " (");
			start_line_put(&line, facts->cpu);
			start_line_put_character(&line, ')');
		} else {
			start_line_put(&line, facts->cpu);
		}
	}

	/* Succeeded: the line is worded. */
	return 1;
}

/* Words the line of the loader's version and the memory. */
static void
start_memory_line(
	char *text,
	size_t size,
	const struct zbl_start_facts *facts)
{
	struct start_line line;
	int has_version;

	/* The name and the version. */
	start_line_begin(&line, text, size);
	start_line_put(&line, start_indent);
	start_line_put(&line, "zedBSD Boot");
	has_version = start_has_text(facts->version);
	if (has_version) {
		start_line_put_character(&line, ' ');
		start_line_put(&line, facts->version);
	}

	/* The memory, where it is known. */
	if (facts->memory_megabytes != 0U) {
		start_line_put(&line, ", ");
		start_line_put_number(&line, facts->memory_megabytes);
		start_line_put(&line, " MB memory installed.");
	}
}

/* Words the line of the network interface's address. */
static void
start_ethernet_line(
	char *text,
	size_t size,
	const uint8_t *address)
{
	struct start_line line;
	unsigned index;

	/* The six bytes separated by colons, and a full stop. */
	start_line_begin(&line, text, size);
	start_line_put(&line, start_indent);
	start_line_put(&line, "Ethernet address ");
	for (index = 0U; index < 6U; index++) {
		if (index != 0U)
			start_line_put_character(&line, ':');
		start_line_put_byte(&line, address[index]);
	}
	start_line_put_character(&line, '.');
}

/*
 * Writes a notice from a row on, breaking it at spaces into at most two rows;
 * what does not fit in them is dropped.  Reports the row after it.
 */
static unsigned
start_wrap_notice(
	struct zbl_start_screen *screen,
	unsigned row,
	const char *text,
	unsigned columns)
{
	size_t length;
	size_t cut;
	unsigned line;

	/* No row can hold anything without columns. */
	if (columns == 0U)
		return row;

	/* Each row takes as much as fits, broken at the last space in it. */
	for (line = 0U; line < START_WRAP_ROWS && *text != '\0'; line++) {
		length = start_length(text);
		cut = length;
		if (length > columns) {
			/* The last space that still leaves the row within the columns. */
			cut = columns;
			while (cut != 0U && text[cut] != ' ')
				cut--;

			/* A word longer than a row is broken at the columns. */
			if (cut == 0U)
				cut = columns;
		}
		start_row_set(screen, row, text, cut, columns);
		row++;

		/* The spaces the row was broken at are not carried on. */
		text += cut;
		while (*text == ' ')
			text++;
	}

	/* Succeeded: the next row is free. */
	return row;
}

/*
 * Writes the line of what is started from a row on, folded at the columns into
 * at most two rows; a second row that leaves something out ends with dots.
 * Reports the row after it.
 */
static unsigned
start_wrap_boot(
	struct zbl_start_screen *screen,
	unsigned row,
	const char *text,
	unsigned columns)
{
	size_t length;
	unsigned index;

	/* The first row. */
	length = start_length(text);
	start_row_set(screen, row, text, length, columns);
	row++;
	if (length <= columns)
		return row;

	/* The second row. */
	start_row_set(screen, row, text + columns, length - columns, columns);

	/* Dots over the end of it when there is still more. */
	if (length > (size_t)columns * START_WRAP_ROWS && columns >= 3U) {
		for (index = columns - 3U; index < columns; index++)
			screen->lines[row][index] = '.';
	}

	/* Succeeded: the next row is free. */
	return row + 1U;
}

/* Reports the length of a mark of trade at the start of a text, or 0. */
static int
start_mark_length(
	const char *text)
{
	static const char *const marks[] = { "(r)", "(tm)", "(c)" };
	const char *mark;
	unsigned entry;
	int index;

	/* Each mark, in either case. */
	for (entry = 0U; entry < sizeof(marks) / sizeof(marks[0]); entry++) {
		mark = marks[entry];
		for (index = 0; mark[index] != '\0' && start_lower(text[index]) == mark[index]; index++)
			continue;
		if (mark[index] == '\0')
			return index;
	}

	/* Succeeded: no mark begins here. */
	return 0;
}
