/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Editing zedbsd.cfg and deciding whether a text may be booted or saved.
 *
 * Every edit is written with two steps: one that reads the next line of a
 * text and one that replaces a range of bytes with others, so the bytes
 * outside the lines being edited are only ever moved, never rewritten.  A
 * choice of image or partition takes several edits, so it works on a copy in
 * the caller's scratch room and takes the copy only when all of them fit.
 *
 * No C library is called, and no large object is kept on the stack.
 */

#include "boot-config-edit.h"

/* The names of the lines the loader alone reads start with this. */
#define MENU_PREFIX "menu."

/* A kernel or logo path that is on the root partition starts with this. */
#define ROOT_PREFIX "rootpart:"

/* What puts an image's name on the boot volume. */
#define BOOT0_PREFIX "boot0:"

/* The kernel of a partition configuration that remembers none. */
#define ROOT_KERNEL "rootpart:/boot/vmunix"

/* How many swap lines a configuration may name, swap0 to swap3. */
#define SWAP_COUNT 4U

/*
 * One line of a text, as offsets into it.
 *
 * It describes the text only until the text is next changed.
 */
struct text_line {
	/* Where the line starts. */
	size_t start;

	/* The bytes of the line, without its ending. */
	size_t length;

	/* The bytes of the ending: 0 for a last line without one, 1 for LF, 2 for CRLF. */
	size_t ending;

	/* Where the first '=' is within the line, or length when there is none. */
	size_t equal;
};

/* The swap lines' names, by their number. */
static const char *const swap_names[SWAP_COUNT] = {
	"swap0", "swap1", "swap2", "swap3",
};

/* The names the swap lines are set aside under while an image is booted. */
static const char *const menu_swap_names[SWAP_COUNT] = {
	"menu.swap0", "menu.swap1", "menu.swap2", "menu.swap3",
};

static int line_next(const unsigned char *text, size_t size, size_t position, struct text_line *line);
static size_t text_length(const char *string);
static int bytes_start(const unsigned char *bytes, size_t length, const char *prefix);
static int bytes_are(const unsigned char *bytes, size_t length, const char *string);
static unsigned char byte_upper(unsigned char byte);
static int bytes_are_in_any_case(const unsigned char *bytes, size_t length, const char *string);
static int byte_plain(unsigned char byte);
static int name_valid(const char *name);
static int value_valid(const char *value);
static int file_name_valid(const char *name);
static int value_is_block(const unsigned char *value, size_t length);
static int line_has_name(const unsigned char *text, const struct text_line *line, const char *name);
static int line_find(const struct zbl_config *config, const char *name, struct text_line *line);
static int text_splice(struct zbl_config *config, size_t at, size_t old_length, const char *bytes, size_t new_length);
static void lines_remove(struct zbl_config *config, const char *name, size_t position);
static const char *file_ending(const struct zbl_config *config);
static enum zbl_config_result set_measure(const struct zbl_config *config, const char *name, const char *value);
static enum zbl_config_result line_append(struct zbl_config *config, const char *name, const char *value);
static enum zbl_config_result line_set(struct zbl_config *config, const char *name, const char *value);
static enum zbl_config_result line_rename(struct zbl_config *config, const char *name, const char *new_name);
static enum zbl_config_result limits_check(const struct zbl_config *config);
static void config_copy(struct zbl_config *to, const struct zbl_config *from);
static void image_reference(char *reference, const char *name);
static enum zbl_config_result image_edit(struct zbl_config *config, const char *system, const char *data, const char *kernel);
static enum zbl_config_result partition_edit(struct zbl_config *config, const char *rootpart);
static int form_check(const void *source, size_t size, const char *uuid, struct zbl_config_workspace *workspace, struct zbl_config_report *report);
static unsigned source_line_number(const unsigned char *source, size_t size, unsigned number);

/* Takes a file's bytes as the configuration's text. */
enum zbl_config_result
zbl_config_load(
	struct zbl_config *config,
	const void *bytes,
	size_t size)
{
	const unsigned char *source;
	size_t index;

	/* Refuses a file beyond the loader's bound. */
	if (size > ZBL_KERN_CONFIG_FILE_MAX)
		return ZBL_CONFIG_FILE_TOO_LONG;

	/* Copies the bytes as they are. */
	source = bytes;
	for (index = 0U; index < size; index++)
		config->text[index] = source[index];
	config->size = size;

	/* Succeeded: the text is the file's. */
	return ZBL_CONFIG_OK;
}

/* Finds the value of a name's index-th line that has one. */
size_t
zbl_config_get(
	const struct zbl_config *config,
	const char *name,
	unsigned index,
	const char **value)
{
	struct text_line line;
	size_t position;
	size_t length;
	unsigned seen;
	int more;
	int named;

	/* Walks the lines, counting those of the name that have a value. */
	position = 0U;
	seen = 0U;
	for (;;) {
		/* Reads the next line; past the last one there is no such line. */
		more = line_next(config->text, config->size, position, &line);
		if (!more)
			break;
		position = line.start + line.length + line.ending;

		/* Another name's line does not count. */
		named = line_has_name(config->text, &line, name);
		if (!named)
			continue;

		/* A line without a value gives nothing to read. */
		length = line.length - line.equal - 1U;
		if (length == 0U)
			continue;

		/* The index-th of the lines that do is the answer. */
		if (seen == index) {
			*value = (const char *)config->text + line.start + line.equal + 1U;
			return length;
		}

		seen++;
	}

	/* There is no such line. */
	return 0U;
}

/* Writes name=value into the configuration. */
enum zbl_config_result
zbl_config_set(
	struct zbl_config *config,
	const char *name,
	const char *value)
{
	enum zbl_config_result error;
	int valid;

	/* Refuses a name the file cannot hold. */
	valid = name_valid(name);
	if (!valid)
		return ZBL_CONFIG_BAD_NAME;

	/* Refuses a value the file cannot hold. */
	valid = value_valid(value);
	if (!valid)
		return ZBL_CONFIG_BAD_VALUE;

	/* Refuses a result beyond the file's bounds, before anything changes. */
	error = set_measure(config, name, value);
	if (error != ZBL_CONFIG_OK)
		return error;

	/* Writes the line. */
	error = line_set(config, name, value);
	if (error != ZBL_CONFIG_OK)
		return error;

	/* Succeeded: the name has the value on one line. */
	return ZBL_CONFIG_OK;
}

/* Removes every line of a name. */
void
zbl_config_unset(
	struct zbl_config *config,
	const char *name)
{
	/* Removes the name's lines from the start of the text on. */
	lines_remove(config, name, 0U);
}

/* Copies a text without its menu. lines. */
size_t
zbl_config_strip_menu(
	const void *source,
	size_t size,
	void *output)
{
	const unsigned char *bytes;
	unsigned char *written;
	struct text_line line;
	size_t position;
	size_t at;
	size_t index;
	int more;
	int menu;

	/* Views both texts as bytes. */
	bytes = source;
	written = output;

	/* Copies each line that is not the loader's, ending included. */
	position = 0U;
	at = 0U;
	for (;;) {
		/* Reads the next line. */
		more = line_next(bytes, size, position, &line);
		if (!more)
			break;
		position = line.start + line.length + line.ending;

		/* A menu. line is left out. */
		menu = bytes_start(bytes + line.start, line.length, MENU_PREFIX);
		if (menu)
			continue;

		/* Copies the line. */
		for (index = line.start; index < position; index++) {
			written[at] = bytes[index];
			at++;
		}
	}

	/* Reports the copy's size. */
	return at;
}

/* Reads menu.wait=, whole seconds, as milliseconds. */
unsigned
zbl_config_wait(
	const struct zbl_config *config)
{
	const char *value;
	size_t length;
	size_t index;
	unsigned seconds;

	/* Takes one or two digits; anything else leaves the default. */
	value = NULL;
	length = zbl_config_get(config, "menu.wait", 0U, &value);
	if (length == 0U || length > 2U)
		return ZBL_CONFIG_WAIT_DEFAULT_MS;

	/* Reads the digits as a decimal number. */
	seconds = 0U;
	for (index = 0U; index < length; index++) {
		if (value[index] < '0' || value[index] > '9')
			return ZBL_CONFIG_WAIT_DEFAULT_MS;
		seconds = seconds * 10U + (unsigned)(value[index] - '0');
	}

	/* A number beyond the bound leaves the default. */
	if (seconds > ZBL_CONFIG_WAIT_MAX_SECONDS)
		return ZBL_CONFIG_WAIT_DEFAULT_MS;

	/* Reports the seconds asked for, as milliseconds. */
	return seconds * 1000U;
}

/* Reports whether the configuration boots an image. */
int
zbl_config_uses_image(
	const struct zbl_config *config)
{
	struct text_line line;
	int found;

	/* An overlay-root= line is what makes it an image configuration. */
	found = line_find(config, "overlay-root", &line);

	/* Reports whether there is one. */
	return found;
}

/* Changes the configuration to boot images on the boot volume. */
enum zbl_config_result
zbl_config_choose_image(
	struct zbl_config *config,
	struct zbl_config *scratch,
	const char *system,
	const char *data,
	const char *kernel)
{
	enum zbl_config_result error;
	int valid;

	/* Refuses a system image name that is not a file at the volume's top. */
	valid = file_name_valid(system);
	if (!valid)
		return ZBL_CONFIG_BAD_VALUE;

	/* Refuses such a data image name. */
	valid = file_name_valid(data);
	if (!valid)
		return ZBL_CONFIG_BAD_VALUE;

	/* Refuses such a kernel name, when a kernel is given. */
	if (kernel != NULL) {
		valid = file_name_valid(kernel);
		if (!valid)
			return ZBL_CONFIG_BAD_VALUE;
	}

	/* Edits a copy, so a failure part way leaves the configuration alone. */
	config_copy(scratch, config);
	error = image_edit(scratch, system, data, kernel);
	if (error != ZBL_CONFIG_OK)
		return error;

	/* Refuses a result with too many or too long lines. */
	error = limits_check(scratch);
	if (error != ZBL_CONFIG_OK)
		return error;

	/* Takes the copy. */
	config_copy(config, scratch);

	/* Succeeded: the configuration boots the images. */
	return ZBL_CONFIG_OK;
}

/* Changes the configuration to boot a partition. */
enum zbl_config_result
zbl_config_choose_partition(
	struct zbl_config *config,
	struct zbl_config *scratch,
	const char *rootpart)
{
	enum zbl_config_result error;
	int valid;
	int image;

	/* Refuses a partition value the file cannot hold. */
	if (rootpart != NULL) {
		valid = value_valid(rootpart);
		if (!valid)
			return ZBL_CONFIG_BAD_VALUE;
	}

	/* A partition configuration with no other partition chosen is already right. */
	image = zbl_config_uses_image(config);
	if (!image && rootpart == NULL)
		return ZBL_CONFIG_OK;

	/* Edits a copy, so a failure part way leaves the configuration alone. */
	config_copy(scratch, config);
	error = partition_edit(scratch, rootpart);
	if (error != ZBL_CONFIG_OK)
		return error;

	/* Refuses a result with too many or too long lines. */
	error = limits_check(scratch);
	if (error != ZBL_CONFIG_OK)
		return error;

	/* Takes the copy. */
	config_copy(config, scratch);

	/* Succeeded: the configuration boots a partition. */
	return ZBL_CONFIG_OK;
}

/* Reports whether boot0= names the selected volume. */
int
zbl_config_boot0_is(
	const struct zbl_config *config,
	const char *uuid,
	const char *partuuid)
{
	struct text_line line;
	const unsigned char *value;
	size_t position;
	size_t length;
	unsigned count;
	int more;
	int named;
	int prefixed;
	int same;

	/* Finds the boot0= lines and keeps the value of the last. */
	position = 0U;
	count = 0U;
	value = NULL;
	length = 0U;
	for (;;) {
		/* Reads the next line. */
		more = line_next(config->text, config->size, position, &line);
		if (!more)
			break;
		position = line.start + line.length + line.ending;

		/* Another name's line is not the question. */
		named = line_has_name(config->text, &line, "boot0");
		if (!named)
			continue;

		value = config->text + line.start + line.equal + 1U;
		length = line.length - line.equal - 1U;
		count++;
	}

	/* Without a line the loader names the selected volume itself. */
	if (count == 0U)
		return 1;

	/* Two lines leave it unsettled which one the kernel reads. */
	if (count > 1U)
		return 0;

	/* The volume's serial, in either case. */
	prefixed = bytes_start(value, length, "UUID=");
	if (prefixed) {
		same = bytes_are_in_any_case(value + 5U, length - 5U, uuid);
		return same;
	}

	/* The partition's GUID, in either case, when it is known. */
	prefixed = bytes_start(value, length, "PARTUUID=");
	if (prefixed && partuuid != NULL) {
		same = bytes_are_in_any_case(value + 9U, length - 9U, partuuid);
		return same;
	}

	/* A label or a device path cannot be told to be this volume. */
	return 0;
}

/* Runs a text through the loader's parsers for one use. */
int
zbl_config_check(
	const void *source,
	size_t size,
	enum zbl_config_use use,
	const char *uuid,
	struct zbl_config_workspace *workspace,
	struct zbl_config_report *report)
{
	size_t stripped_size;
	int passed;

	/* Starts with nothing usable and no line to blame. */
	report->usable = 0;
	report->line = 0U;

	/* Refuses a file beyond the loader's bound without copying it. */
	if (size > ZBL_KERN_CONFIG_FILE_MAX) {
		report->reason = zbl_uefi_kern_config_result_name(ZBL_UEFI_KERN_CONFIG_FILE_TOO_LONG);
		return 0;
	}

	/* A saved file is read by an older loader too, menu. lines and all. */
	if (use == ZBL_CONFIG_FOR_SAVE) {
		passed = form_check(source, size, uuid, workspace, report);
		if (!passed)
			return 0;
	}

	/* Checks the form this loader boots, last, so the workspace holds its result. */
	stripped_size = zbl_config_strip_menu(source, size, workspace->stripped);
	passed = form_check(workspace->stripped, stripped_size, uuid, workspace, report);
	if (!passed) {
		/* Names the line by where it is in the whole file. */
		if (report->line != 0U)
			report->line = source_line_number(source, size, report->line);

		return 0;
	}

	/* Succeeded: the text may be used. */
	report->usable = 1;
	return 1;
}

/* Names an edit result for a loader message. */
const char *
zbl_config_result_name(
	enum zbl_config_result result)
{
	/* Names each result; anything else is unknown. */
	switch (result) {
	case ZBL_CONFIG_OK:
		return "ok";
	case ZBL_CONFIG_NOT_FOUND:
		return "not-found";
	case ZBL_CONFIG_BAD_NAME:
		return "bad-name";
	case ZBL_CONFIG_BAD_VALUE:
		return "bad-value";
	case ZBL_CONFIG_FILE_TOO_LONG:
		return "file-too-long";
	case ZBL_CONFIG_TOO_MANY_LINES:
		return "too-many-lines";
	case ZBL_CONFIG_LINE_TOO_LONG:
		return "line-too-long";
	case ZBL_CONFIG_NEEDS_KERNEL:
		return "needs-kernel";
	case ZBL_CONFIG_NO_PARTITION:
		return "no-partition";
	default:
		return "unknown";
	}
}

/*
 * Reads the line that starts at position, counted as the loader's parser
 * counts them.  Returns 0 when the text ends there.
 */
static int
line_next(
	const unsigned char *text,
	size_t size,
	size_t position,
	struct text_line *line)
{
	size_t end;

	/* The text's end is no line, so a final LF adds none. */
	if (position >= size)
		return 0;

	/* Finds the line's LF. */
	end = position;
	while (end < size && text[end] != '\n')
		end++;

	/* Separates the line from its ending; a CR counts to the ending only before an LF. */
	line->start = position;
	line->length = end - position;
	line->ending = 0U;
	if (end < size) {
		line->ending = 1U;
		if (line->length != 0U && text[end - 1U] == '\r') {
			line->length--;
			line->ending = 2U;
		}
	}

	/* Finds the first '=', which ends the name. */
	line->equal = 0U;
	while (line->equal < line->length && text[position + line->equal] != '=')
		line->equal++;

	/* Succeeded: there is a line. */
	return 1;
}

/* Measures a string. */
static size_t
text_length(
	const char *string)
{
	size_t length;

	/* Counts the bytes before the NUL. */
	length = 0U;
	while (string[length] != '\0')
		length++;

	/* Reports the length. */
	return length;
}

/* Reports whether bytes start with a prefix. */
static int
bytes_start(
	const unsigned char *bytes,
	size_t length,
	const char *prefix)
{
	size_t index;

	/* Compares each byte of the prefix, stopping at the end of the bytes. */
	for (index = 0U; prefix[index] != '\0'; index++) {
		if (index >= length)
			return 0;
		if (bytes[index] != (unsigned char)prefix[index])
			return 0;
	}

	/* Succeeded: the bytes start with the prefix. */
	return 1;
}

/* Reports whether bytes are exactly a string. */
static int
bytes_are(
	const unsigned char *bytes,
	size_t length,
	const char *string)
{
	size_t string_length;
	int starts;

	/* Bytes of another length are not the string. */
	string_length = text_length(string);
	if (string_length != length)
		return 0;

	/* Compares every byte. */
	starts = bytes_start(bytes, length, string);

	/* Reports whether they all matched. */
	return starts;
}

/* Turns an ASCII small letter into the capital one. */
static unsigned char
byte_upper(
	unsigned char byte)
{
	/* Any other byte stays as it is. */
	if (byte < 'a' || byte > 'z')
		return byte;

	/* Reports the capital letter. */
	return (unsigned char)(byte - 'a' + 'A');
}

/* Reports whether bytes are a string when the case of letters is ignored. */
static int
bytes_are_in_any_case(
	const unsigned char *bytes,
	size_t length,
	const char *string)
{
	size_t string_length;
	size_t index;
	unsigned char left;
	unsigned char right;

	/* Bytes of another length are not the string. */
	string_length = text_length(string);
	if (string_length != length)
		return 0;

	/* Compares every byte as capitals. */
	for (index = 0U; index < length; index++) {
		left = byte_upper(bytes[index]);
		right = byte_upper((unsigned char)string[index]);
		if (left != right)
			return 0;
	}

	/* Succeeded: they are the same. */
	return 1;
}

/* Reports whether a byte may stand in a name or a value. */
static int
byte_plain(
	unsigned char byte)
{
	/* Blanks, controls and bytes beyond ASCII are refused by the parser. */
	if (byte < 0x21U || byte > 0x7eU)
		return 0;

	/* So are quoting, comment and escape syntax. */
	if (byte == '"' ||
	    byte == '\'' ||
	    byte == '#' ||
	    byte == ';' ||
	    byte == '\\')
		return 0;

	/* Succeeded: the byte is plain text. */
	return 1;
}

/* Reports whether a string can be a line's name. */
static int
name_valid(
	const char *name)
{
	size_t index;
	int plain;

	/* A line needs a name. */
	if (name[0] == '\0')
		return 0;

	/* Every byte is plain, and none is the '=' that ends the name. */
	for (index = 0U; name[index] != '\0'; index++) {
		plain = byte_plain((unsigned char)name[index]);
		if (!plain || name[index] == '=')
			return 0;
	}

	/* Succeeded: the name can be written. */
	return 1;
}

/* Reports whether a string can be a line's value. */
static int
value_valid(
	const char *value)
{
	size_t index;
	int plain;

	/* A line needs a value. */
	if (value[0] == '\0')
		return 0;

	/* Every byte is plain. */
	for (index = 0U; value[index] != '\0'; index++) {
		plain = byte_plain((unsigned char)value[index]);
		if (!plain)
			return 0;
	}

	/* Succeeded: the value can be written. */
	return 1;
}

/* Reports whether a string names a file at the top of the boot volume. */
static int
file_name_valid(
	const char *name)
{
	size_t index;
	int valid;

	/* The name is also written as a value. */
	valid = value_valid(name);
	if (!valid)
		return 0;

	/* A separator would name a directory or a volume. */
	for (index = 0U; name[index] != '\0'; index++) {
		if (name[index] == '/' || name[index] == ':')
			return 0;
	}

	/* Refuses a name beyond the bound. */
	if (index > ZBL_CONFIG_NAME_MAX)
		return 0;

	/* Succeeded: it is a plain file name. */
	return 1;
}

/* Reports whether a swap value selects a block device rather than a file. */
static int
value_is_block(
	const unsigned char *value,
	size_t length)
{
	/* The forms the parser leaves unqualified for a swap area. */
	static const char *const prefixes[] = {
		"/dev/", "UUID=", "LABEL=", "PARTUUID=", "PARTLABEL=",
	};
	size_t index;
	int starts;

	/* Compares the value with each form. */
	for (index = 0U; index < sizeof(prefixes) / sizeof(prefixes[0]); index++) {
		starts = bytes_start(value, length, prefixes[index]);
		if (starts)
			return 1;
	}

	/* The value is a file. */
	return 0;
}

/* Reports whether a line has a name and a '=' after it. */
static int
line_has_name(
	const unsigned char *text,
	const struct text_line *line,
	const char *name)
{
	int same;

	/* A line without '=' has no name. */
	if (line->equal == line->length)
		return 0;

	/* Compares the whole of the text before the '='. */
	same = bytes_are(text + line->start, line->equal, name);

	/* Reports whether it is the name. */
	return same;
}

/* Finds the first line of a name.  Returns 0 when there is none. */
static int
line_find(
	const struct zbl_config *config,
	const char *name,
	struct text_line *line)
{
	size_t position;
	int more;
	int named;

	/* Walks the lines until one has the name. */
	position = 0U;
	for (;;) {
		/* Reads the next line; past the last one the name is absent. */
		more = line_next(config->text, config->size, position, line);
		if (!more)
			break;

		/* The first line of the name is the answer. */
		named = line_has_name(config->text, line, name);
		if (named)
			return 1;

		position = line->start + line->length + line->ending;
	}

	/* The name is absent. */
	return 0;
}

/*
 * Replaces old_length bytes at an offset with new_length others, moving what
 * follows.  Returns 0 and changes nothing when the text would not fit.
 */
static int
text_splice(
	struct zbl_config *config,
	size_t at,
	size_t old_length,
	const char *bytes,
	size_t new_length)
{
	size_t tail;
	size_t index;

	/* Refuses a text beyond the file's bound. */
	if (config->size - old_length + new_length > ZBL_KERN_CONFIG_FILE_MAX)
		return 0;

	/* Moves the tail, from its far end when it moves up so nothing is overwritten. */
	tail = config->size - at - old_length;
	if (new_length > old_length) {
		for (index = tail; index != 0U; index--)
			config->text[at + new_length + index - 1U] = config->text[at + old_length + index - 1U];
	} else if (new_length < old_length) {
		for (index = 0U; index < tail; index++)
			config->text[at + new_length + index] = config->text[at + old_length + index];
	}

	/* Writes the new bytes into the gap. */
	for (index = 0U; index < new_length; index++)
		config->text[at + index] = (unsigned char)bytes[index];
	config->size = config->size - old_length + new_length;

	/* Succeeded: the range is replaced. */
	return 1;
}

/* Removes the lines of a name, ending and all, from a line's start on. */
static void
lines_remove(
	struct zbl_config *config,
	const char *name,
	size_t position)
{
	struct text_line line;
	int more;
	int named;

	/* Walks the lines, closing the gap each line of the name leaves. */
	for (;;) {
		/* Reads the next line. */
		more = line_next(config->text, config->size, position, &line);
		if (!more)
			break;

		/*
		 * Removes a line of the name; the next one then starts here.
		 * A text that only shrinks always fits.
		 */
		named = line_has_name(config->text, &line, name);
		if (named) {
			(void)text_splice(config, line.start, line.length + line.ending, "", 0U);
		} else {
			position = line.start + line.length + line.ending;
		}
	}
}

/* Gives the line ending of the file, which is that of its first line. */
static const char *
file_ending(
	const struct zbl_config *config)
{
	struct text_line line;
	int more;

	/* A file is CRLF when its first line ends so. */
	more = line_next(config->text, config->size, 0U, &line);
	if (more && line.ending == 2U)
		return "\r\n";

	/* Any other file is LF. */
	return "\n";
}

/* Reports whether setting a name leaves the file within its three bounds. */
static enum zbl_config_result
set_measure(
	const struct zbl_config *config,
	const char *name,
	const char *value)
{
	struct text_line line;
	const char *ending;
	size_t position;
	size_t written;
	size_t size;
	size_t lines;
	int more;
	int named;
	int found;
	int long_line;

	/* The line to be written is name, '=' and value. */
	written = text_length(name) + 1U + text_length(value);
	long_line = 0;
	if (written > ZBL_KERN_CONFIG_LINE_MAX)
		long_line = 1;

	/* Counts the bytes and lines of the result, line by line. */
	size = config->size;
	lines = 0U;
	found = 0;
	position = 0U;
	for (;;) {
		/* Reads the next line. */
		more = line_next(config->text, config->size, position, &line);
		if (!more)
			break;
		position = line.start + line.length + line.ending;

		/* The first line of the name is rewritten and the later ones go. */
		named = line_has_name(config->text, &line, name);
		if (named) {
			if (found) {
				size -= line.length + line.ending;
			} else {
				size = size - line.length + written;
				lines++;
				found = 1;
			}
			continue;
		}

		/* Every other line stays. */
		lines++;
		if (line.length > ZBL_KERN_CONFIG_LINE_MAX)
			long_line = 1;
	}

	/* A new line is appended, after ending a last line that has no ending. */
	if (!found) {
		ending = file_ending(config);
		if (config->size != 0U && config->text[config->size - 1U] != '\n')
			size += text_length(ending);
		size += written + text_length(ending);
		lines++;
	}

	/* Refuses a result beyond the file's bytes. */
	if (size > ZBL_KERN_CONFIG_FILE_MAX)
		return ZBL_CONFIG_FILE_TOO_LONG;

	/* Refuses a result beyond its lines. */
	if (lines > ZBL_KERN_CONFIG_LINE_COUNT_MAX)
		return ZBL_CONFIG_TOO_MANY_LINES;

	/* Refuses a result with a line beyond its length. */
	if (long_line)
		return ZBL_CONFIG_LINE_TOO_LONG;

	/* Succeeded: the result fits. */
	return ZBL_CONFIG_OK;
}

/* Appends name=value as a new last line; only the file's bytes are bounded here. */
static enum zbl_config_result
line_append(
	struct zbl_config *config,
	const char *name,
	const char *value)
{
	const char *ending;
	size_t ending_length;
	size_t name_length;
	size_t value_length;
	int fitted;

	/* Measures the pieces of the new line. */
	ending = file_ending(config);
	ending_length = text_length(ending);
	name_length = text_length(name);
	value_length = text_length(value);

	/* Ends a last line that has no ending. */
	if (config->size != 0U && config->text[config->size - 1U] != '\n') {
		fitted = text_splice(config, config->size, 0U, ending, ending_length);
		if (!fitted)
			return ZBL_CONFIG_FILE_TOO_LONG;
	}

	/* Adds the name. */
	fitted = text_splice(config, config->size, 0U, name, name_length);
	if (!fitted)
		return ZBL_CONFIG_FILE_TOO_LONG;

	/* Adds the '='. */
	fitted = text_splice(config, config->size, 0U, "=", 1U);
	if (!fitted)
		return ZBL_CONFIG_FILE_TOO_LONG;

	/* Adds the value. */
	fitted = text_splice(config, config->size, 0U, value, value_length);
	if (!fitted)
		return ZBL_CONFIG_FILE_TOO_LONG;

	/* Ends the new line. */
	fitted = text_splice(config, config->size, 0U, ending, ending_length);
	if (!fitted)
		return ZBL_CONFIG_FILE_TOO_LONG;

	/* Succeeded: the line is the last one. */
	return ZBL_CONFIG_OK;
}

/*
 * Writes name=value into the first line of the name and removes the later
 * ones, or appends it.  Only the file's bytes are bounded here; the lines
 * are the caller's to check.
 */
static enum zbl_config_result
line_set(
	struct zbl_config *config,
	const char *name,
	const char *value)
{
	struct text_line line;
	enum zbl_config_result error;
	size_t value_length;
	int found;
	int fitted;

	/* A name that is absent gets a line of its own. */
	found = line_find(config, name, &line);
	if (!found) {
		error = line_append(config, name, value);
		if (error != ZBL_CONFIG_OK)
			return error;

		return ZBL_CONFIG_OK;
	}

	/* Removes the later lines first, which makes room and leaves the first where it is. */
	lines_remove(config, name, line.start + line.length + line.ending);

	/* Replaces the value, keeping the line's ending. */
	value_length = text_length(value);
	fitted = text_splice(config, line.start + line.equal + 1U, line.length - line.equal - 1U, value, value_length);
	if (!fitted)
		return ZBL_CONFIG_FILE_TOO_LONG;

	/* Succeeded: the name has the value on one line. */
	return ZBL_CONFIG_OK;
}

/*
 * Gives the first line of a name another name, in place.  Lines of the new
 * name are removed first, and the later lines of the old name afterwards, so
 * that neither name is left behind.  An absent name changes nothing.
 */
static enum zbl_config_result
line_rename(
	struct zbl_config *config,
	const char *name,
	const char *new_name)
{
	struct text_line line;
	size_t new_length;
	int found;
	int fitted;

	/* Without the line there is nothing to move, and the new name's line stays. */
	found = line_find(config, name, &line);
	if (!found)
		return ZBL_CONFIG_OK;

	/* Removes the lines the new name already has. */
	lines_remove(config, new_name, 0U);

	/* Finds the line again, as the removal may have moved it. */
	found = line_find(config, name, &line);
	if (!found)
		return ZBL_CONFIG_OK;

	/* Writes the new name over the old one. */
	new_length = text_length(new_name);
	fitted = text_splice(config, line.start, line.equal, new_name, new_length);
	if (!fitted)
		return ZBL_CONFIG_FILE_TOO_LONG;

	/* Removes the repeats of the old name. */
	lines_remove(config, name, 0U);

	/* Succeeded: the line has the new name. */
	return ZBL_CONFIG_OK;
}

/* Reports whether a text is within the loader's bounds on lines. */
static enum zbl_config_result
limits_check(
	const struct zbl_config *config)
{
	struct text_line line;
	size_t position;
	size_t lines;
	int more;
	int long_line;

	/* Counts the lines and notes a long one. */
	position = 0U;
	lines = 0U;
	long_line = 0;
	for (;;) {
		/* Reads the next line. */
		more = line_next(config->text, config->size, position, &line);
		if (!more)
			break;
		position = line.start + line.length + line.ending;

		/* Counts the line and notes one beyond its length. */
		lines++;
		if (line.length > ZBL_KERN_CONFIG_LINE_MAX)
			long_line = 1;
	}

	/* Refuses too many lines. */
	if (lines > ZBL_KERN_CONFIG_LINE_COUNT_MAX)
		return ZBL_CONFIG_TOO_MANY_LINES;

	/* Refuses a line beyond its length. */
	if (long_line)
		return ZBL_CONFIG_LINE_TOO_LONG;

	/* Succeeded: the lines fit. */
	return ZBL_CONFIG_OK;
}

/* Copies a configuration byte by byte; there is no memcpy in the loader. */
static void
config_copy(
	struct zbl_config *to,
	const struct zbl_config *from)
{
	size_t index;

	/* Copies the text and its size. */
	for (index = 0U; index < from->size; index++)
		to->text[index] = from->text[index];
	to->size = from->size;
}

/* Writes boot0: and a file name, which the caller has checked, into a buffer. */
static void
image_reference(
	char *reference,
	const char *name)
{
	/* The qualifier that puts a file on the boot volume. */
	static const char qualifier[] = BOOT0_PREFIX;
	size_t at;
	size_t index;

	/* Writes the qualifier. */
	for (at = 0U; qualifier[at] != '\0'; at++)
		reference[at] = qualifier[at];

	/* Writes the name after it and terminates the text. */
	for (index = 0U; name[index] != '\0'; index++) {
		reference[at] = name[index];
		at++;
	}
	reference[at] = '\0';
}

/*
 * Makes the edits of a choice of images, setting aside what only a partition
 * configuration may hold.
 */
static enum zbl_config_result
image_edit(
	struct zbl_config *config,
	const char *system,
	const char *data,
	const char *kernel)
{
	char reference[sizeof(BOOT0_PREFIX) + ZBL_CONFIG_NAME_MAX];
	const char *value;
	enum zbl_config_result error;
	size_t length;
	unsigned index;
	int image;
	int block;
	int on_root;

	/* Tells which kind of configuration is being left. */
	image = zbl_config_uses_image(config);

	/* The kernel refuses a root and swap partitions beside an image. */
	if (!image) {
		error = line_rename(config, "rootpart", "menu.rootpart");
		if (error != ZBL_CONFIG_OK)
			return error;

		/* A swap file stays; a swap partition is set aside. */
		for (index = 0U; index < SWAP_COUNT; index++) {
			value = NULL;
			length = zbl_config_get(config, swap_names[index], 0U, &value);
			block = value_is_block((const unsigned char *)value, length);
			if (!block)
				continue;

			error = line_rename(config, swap_names[index], menu_swap_names[index]);
			if (error != ZBL_CONFIG_OK)
				return error;
		}
	}

	/* A logo on the root cannot be read without rootpart=. */
	value = NULL;
	length = zbl_config_get(config, "logo", 0U, &value);
	on_root = bytes_start((const unsigned char *)value, length, ROOT_PREFIX);
	if (on_root) {
		error = line_rename(config, "logo", "menu.logo");
		if (error != ZBL_CONFIG_OK)
			return error;
	}

	/* An image boots only a kernel on the boot volume. */
	if (kernel != NULL) {
		/* Remembers the partition's kernel before naming the image's one. */
		if (!image) {
			error = line_rename(config, "kernel", "menu.kernel");
			if (error != ZBL_CONFIG_OK)
				return error;
		}

		error = line_set(config, "kernel", kernel);
		if (error != ZBL_CONFIG_OK)
			return error;
	} else {
		value = NULL;
		length = zbl_config_get(config, "kernel", 0U, &value);
		on_root = bytes_start((const unsigned char *)value, length, ROOT_PREFIX);
		if (on_root)
			return ZBL_CONFIG_NEEDS_KERNEL;
	}

	/* Names the system image. */
	image_reference(reference, system);
	error = line_set(config, "overlay-root", reference);
	if (error != ZBL_CONFIG_OK)
		return error;

	/* Names the data image. */
	image_reference(reference, data);
	error = line_set(config, "overlay-data", reference);
	if (error != ZBL_CONFIG_OK)
		return error;

	/* Succeeded: the edits are made. */
	return ZBL_CONFIG_OK;
}

/*
 * Makes the edits of a choice of partition, taking back what was set aside
 * when an image was chosen.  A partition configuration comes here only with
 * a rootpart to set.
 */
static enum zbl_config_result
partition_edit(
	struct zbl_config *config,
	const char *rootpart)
{
	struct text_line line;
	enum zbl_config_result error;
	unsigned index;
	int image;
	int remembered;
	int taken;

	/* A partition configuration only changes its partition. */
	image = zbl_config_uses_image(config);
	if (!image) {
		error = line_set(config, "rootpart", rootpart);
		if (error != ZBL_CONFIG_OK)
			return error;

		return ZBL_CONFIG_OK;
	}

	/* Leaves the images behind. */
	zbl_config_unset(config, "overlay-root");
	zbl_config_unset(config, "overlay-data");

	/* Takes the partition back, then the one chosen over it. */
	remembered = line_find(config, "menu.rootpart", &line);
	if (remembered) {
		error = line_rename(config, "menu.rootpart", "rootpart");
		if (error != ZBL_CONFIG_OK)
			return error;
	}

	/* Without either there is no partition to boot. */
	if (rootpart != NULL) {
		error = line_set(config, "rootpart", rootpart);
		if (error != ZBL_CONFIG_OK)
			return error;
	} else if (!remembered) {
		return ZBL_CONFIG_NO_PARTITION;
	}

	/* Takes the swap partitions back where no other swap line took their place. */
	for (index = 0U; index < SWAP_COUNT; index++) {
		remembered = line_find(config, menu_swap_names[index], &line);
		if (!remembered)
			continue;

		taken = line_find(config, swap_names[index], &line);
		if (taken) {
			zbl_config_unset(config, menu_swap_names[index]);
			continue;
		}

		error = line_rename(config, menu_swap_names[index], swap_names[index]);
		if (error != ZBL_CONFIG_OK)
			return error;
	}

	/* Takes the root's logo back over any other. */
	error = line_rename(config, "menu.logo", "logo");
	if (error != ZBL_CONFIG_OK)
		return error;

	/* Takes the partition's kernel back, or names the installed one. */
	remembered = line_find(config, "menu.kernel", &line);
	if (remembered) {
		error = line_rename(config, "menu.kernel", "kernel");
		if (error != ZBL_CONFIG_OK)
			return error;
	} else {
		error = line_set(config, "kernel", ROOT_KERNEL);
		if (error != ZBL_CONFIG_OK)
			return error;
	}

	/* Succeeded: the edits are made. */
	return ZBL_CONFIG_OK;
}

/* Runs one form of a file through the loader's two steps and reports a failure. */
static int
form_check(
	const void *source,
	size_t size,
	const char *uuid,
	struct zbl_config_workspace *workspace,
	struct zbl_config_report *report)
{
	enum zbl_uefi_root_config_result split;
	enum zbl_uefi_kern_config_result parsed;
	size_t split_size;
	unsigned line;

	/* Takes the rootpart: prefixes off, as the loader does first. */
	split_size = 0U;
	split = zbl_uefi_root_config_split(source, size, workspace->split, sizeof(workspace->split), &split_size, &workspace->root);
	if (split != ZBL_UEFI_ROOT_CONFIG_OK) {
		report->reason = zbl_uefi_root_config_result_name(split);
		return 0;
	}

	/* Parses what is left. */
	line = 0U;
	parsed = zbl_uefi_kern_config_parse(&workspace->configuration,
					    workspace->split,
					    split_size,
					    uuid,
					    ZBL_KERN_CONFIG_FAT_UUID_LENGTH + 1U,
					    &line);
	report->reason = zbl_uefi_kern_config_result_name(parsed);
	report->line = line;
	if (parsed != ZBL_UEFI_KERN_CONFIG_OK)
		return 0;

	/* Succeeded: the loader takes this form. */
	return 1;
}

/* Turns a line's number in the file without menu. lines into its number in the whole file. */
static unsigned
source_line_number(
	const unsigned char *source,
	size_t size,
	unsigned number)
{
	struct text_line line;
	size_t position;
	unsigned whole;
	unsigned kept;
	int more;
	int menu;

	/* Counts the lines, and among them those the stripped form keeps. */
	position = 0U;
	whole = 0U;
	kept = 0U;
	for (;;) {
		/* Reads the next line. */
		more = line_next(source, size, position, &line);
		if (!more)
			break;
		position = line.start + line.length + line.ending;
		whole++;

		/* A menu. line has no number in the stripped form. */
		menu = bytes_start(source + line.start, line.length, MENU_PREFIX);
		if (menu)
			continue;

		/* The number-th kept line is the one meant. */
		kept++;
		if (kept == number)
			return whole;
	}

	/* No line is to blame. */
	return 0U;
}
