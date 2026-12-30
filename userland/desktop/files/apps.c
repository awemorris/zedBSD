/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The applications that open files: which ones fit a file, and starting
 * one on it.
 *
 * The ways to open a file come from open-with.c (the way the user chose for
 * the file's type, the lists and the built-in table), after the ways of a
 * program, which runs first.  A command that starts with "@terminal " runs
 * the rest in a new terminal window, "@quicklook" shows the file in Quick
 * Look, "@weblink" opens the address of a .url file in the Browser, and
 * "@extract" extracts an archive into a folder beside it (extract.c).
 */

#include "files.h"

#include <keiland/keiland.h>

#include "userland/desktop/paths.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

/* The terminal a "@terminal" command runs in, and the words that mark the special commands. */
#define APPS_TERMINAL		KEILAND_BINDIR "/terminal"
#define APPS_BROWSER		KEILAND_BINDIR "/browser"
#define APPS_QUICKLOOK_WORD	"@quicklook"
#define APPS_WEBLINK_WORD	"@weblink"
#define APPS_EXTRACT_WORD	"@extract"

/* Maximum .url file read size (64 KiB) and maximum extracted URL length. */
#define APPS_URL_FILE_MAX	65536U
#define APPS_URL_MAX		8192U

/* The longest command once the path is put in. */
#define APPS_EXPANDED		(OW_COMMAND + 4 * FM_PATH_MAX)

/*
 * The types that are programs: only a file of these runs directly (every
 * file of a FAT stick has execute bits, a video too, and would otherwise run in a terminal).
 */
#define APPS_PROGRAM_TYPE	"application/x-executable"
#define APPS_SCRIPT_TYPE	"application/x-shellscript"

/*
 * What Run in Terminal runs: the program, then a line saying it ended,
 * kept on the screen until Return (so a command that ends at once does
 * not take its window with it and look as if nothing had happened).
 */
#define APPS_RUN_IN_TERMINAL	"@terminal %f; status=$?; echo; echo \"[The program ended with status $status. Press Return to close this window.]\"; read reply"

/*
 * The libraries a program that opens windows of its own links (a Wayland
 * client, or an X one), which Files starts without a terminal.
 */
#define APPS_WAYLAND_LIBRARY	"libwayland-client.so"
#define APPS_X_LIBRARY		"libX11.so"

/* The most of a program's headers, of its dynamic section and of its string table read to tell what it links. */
#define APPS_ELF_HEADERS	64U
#define APPS_ELF_DYNAMIC	512U
#define APPS_ELF_STRINGS	65536U

/*
 * The application programs are started from, and its window they are
 * started from (fm_apps_attach); NULL before it is attached.  Only the
 * application's thread uses them.
 */
static struct kl_app *apps_app;
static struct kl_window *apps_window;

/* The endings of the archives Files extracts, a longer one before the ones it ends with. */
static const char *const apps_archive_endings[] = {
	".tar.gz",
	".tgz",
	".zip",
	".tar"
};

static int apps_is_program(const struct fm_mime *mime, mode_t mode);
static int apps_opens_windows(const char *path);
static int apps_elf_needs_window(int descriptor);
static int apps_elf_file_offset(const unsigned char *headers, unsigned count, uint64_t address, uint64_t *offset);
static int apps_read_at(int descriptor, uint64_t offset, void *buffer, size_t length);
static uint64_t apps_le(const unsigned char *bytes, unsigned width);
static int apps_expand(const char *command, const char *path, char *expanded, size_t size);
static int apps_quote(const char *path, char *quoted, size_t size);
static int apps_iequal(const char *left, const char *right, size_t length);
static int apps_valid_utf8(const unsigned char *bytes, size_t length);
static int apps_valid_url_value(const char *value, size_t length);

/*
 * Fills the ways a file can be opened, the default first, and reports how
 * many there are (at least one: the built-in viewer fits anything).
 *
 * A file whose mode lets it run is first offered to run in a terminal.
 */
int
fm_apps_for(
	const char *path,
	const struct fm_mime *mime,
	mode_t mode,
	struct ow_way *openers,
	int capacity)
{
	struct ow_way offers[OW_WAYS + 3];
	struct ow_way chosen;
	int program;
	int windows;
	int offered;
	int count;
	int index;
	int error;
	int archive;
	int extract;
	int kept;

	/*
	 * A program runs first: one that opens windows of its own directly
	 * without a terminal, any other in a terminal that stays when it ends.
	 * Only a program's type runs.
	 */
	count = 0;
	program = apps_is_program(mime, mode);
	if (program != 0) {
		windows = apps_opens_windows(path);
		if (windows != 0)
			ow_add(openers, capacity, &count, "Open", "%f");
		ow_add(openers, capacity, &count, "Run in Terminal", APPS_RUN_IN_TERMINAL);
	}

	/* Offers the way the user chose for the type first, when there is one. */
	error = ow_choice(mime->type, &chosen);
	if (error == 0)
		ow_add(openers, capacity, &count, chosen.name, chosen.command);

	/* The lists' and the table's ways, each name once (room for the ones named above). */
	offered = ow_offers(mime->type, offers, OW_WAYS + 3);
	for (index = 0; index < offered; index++)
		ow_add(openers, capacity, &count, offers[index].name, offers[index].command);

	/* Extracting is only for an archive by its name: a document whose contents are a zip is not one. */
	archive = fm_extract_is_archive(path);
	if (archive == 0) {
		kept = 0;
		for (index = 0; index < count; index++) {
			extract = fm_apps_is_extract(&openers[index]);
			if (extract != 0)
				continue;
			openers[kept] = openers[index];
			kept++;
		}
		count = kept;
	}

	/* Reports how many ways there are. */
	return count;
}

/*
 * Tells whether an opener is Quick Look, which the window shows itself
 * rather than starting a program.
 */
int
fm_apps_is_quicklook(
	const struct ow_way *opener)
{
	int match;

	/* The command is the Quick Look word alone. */
	match = strcmp(opener->command, APPS_QUICKLOOK_WORD);
	if (match != 0)
		return 0;

	/* It is Quick Look. */
	return 1;
}

/*
 * Tells whether an opener extracts an archive, which the file manager does
 * itself.
 */
int
fm_apps_is_extract(
	const struct ow_way *opener)
{
	int match;

	/* The command is the extract word alone. */
	match = strcmp(opener->command, APPS_EXTRACT_WORD);
	if (match != 0)
		return 0;

	/* It extracts. */
	return 1;
}

/*
 * Gives the length of an archive's ending of a name or path that Files can
 * extract, or 0 when it has none.
 */
size_t
fm_extract_suffix(
	const char *name)
{
	size_t length;
	size_t ending;
	size_t index;
	int differs;

	/* The first ending, the longer ones first, that the name ends with. */
	length = strlen(name);
	for (index = 0; index < sizeof(apps_archive_endings) / sizeof(apps_archive_endings[0]); index++) {
		ending = strlen(apps_archive_endings[index]);
		if (length < ending)
			continue;
		differs = strcasecmp(name + length - ending, apps_archive_endings[index]);
		if (differs == 0)
			return ending;
	}

	/* No archive's ending. */
	return 0U;
}

/*
 * Tells whether a path is an archive Files extracts: a regular file (or a
 * link to one) whose name has an archive's ending.
 */
int
fm_extract_is_archive(
	const char *path)
{
	struct stat status;
	size_t suffix;
	int error;

	/* The name first, which needs no reading. */
	suffix = fm_extract_suffix(path);
	if (suffix == 0U)
		return 0;

	/* Only a file of bytes. */
	error = stat(path, &status);
	if (error != 0 || !S_ISREG(status.st_mode))
		return 0;

	/* Succeeded: an archive. */
	return 1;
}

/* Gives the application the programs are started from (NULL before fm_apps_attach). */
struct kl_app *
fm_apps_application(
	void)
{
	/* The application attached. */
	return apps_app;
}

/*
 * Attaches the application (and its window, NULL for none) the programs
 * are started from: a program started brings its window to the front from
 * that window.
 */
void
fm_apps_attach(
	struct kl_app *app,
	struct kl_window *window)
{
	/* The application and the window, for the starts to come. */
	apps_app = app;
	apps_window = window;
}

/*
 * Starts an opener's command on a file, apart from the file manager (it
 * outlives the window): a "@terminal" command in a new terminal window,
 * any other by the system's command interpreter.
 *
 * Returns 0, ENAMETOOLONG when the command with the path is too long, or
 * the error of a start that failed.
 */
int
fm_apps_launch(
	const struct ow_way *opener,
	const char *path)
{
	char terminal_command[APPS_EXPANDED + 16];
	char expanded[APPS_EXPANDED];
	char url[APPS_URL_MAX];
	struct kl_launch_options options;
	const char *arguments[3];
	int is_terminal;
	int is_weblink;
	int error;

	/* Web link files parse the URL safely and pass it directly as argv[1] without a shell. */
	memset(&options, 0, sizeof(options));
	options.from = apps_window;
	is_weblink = strcmp(opener->command, APPS_WEBLINK_WORD);
	if (is_weblink == 0) {
		error = fm_apps_read_url(path, url, sizeof(url));
		if (error != 0)
			return error;
		arguments[0] = APPS_BROWSER;
		arguments[1] = url;
		arguments[2] = NULL;
		options.argv = arguments;
		error = kl_launch(apps_app, &options);
		if (error != 0)
			return error;
		fm_log("LAUNCH name=%s url=%s", opener->name, url);
		return 0;
	}

	/* The command with the path put in. */
	error = apps_expand(opener->command, path, expanded, sizeof(expanded));
	if (error != 0)
		return error;

	/* A terminal command: the rest runs in a new terminal window; anything else runs by the command interpreter. */
	is_terminal = strncmp(expanded, OW_TERMINAL_WORD, strlen(OW_TERMINAL_WORD));
	if (is_terminal == 0) {
		snprintf(terminal_command, sizeof(terminal_command), "--command=%s", expanded + strlen(OW_TERMINAL_WORD));
		arguments[0] = APPS_TERMINAL;
		arguments[1] = terminal_command;
		arguments[2] = NULL;
		options.argv = arguments;
	} else {
		options.command = expanded;
	}

	/* The program, on its way apart from the file manager. */
	error = kl_launch(apps_app, &options);
	if (error != 0)
		return error;

	/* The log line the tests wait for. */
	fm_log("LAUNCH name=%s command=%s", opener->name, expanded);

	/* Succeeded: the command is on its way. */
	return 0;
}

/*
 * Parses an INI-style .url document up to APPS_URL_FILE_MAX bytes and extracts
 * a single http: or https: URL from [InternetShortcut].
 *
 * Returns 0 on success, EFBIG if data exceeds 64 KiB, ENAMETOOLONG if out is
 * too small, or EINVAL for malformed UTF-8, syntax, or unsafe URLs.
 */
int
fm_apps_parse_url(
	const char *data,
	size_t size,
	char *out,
	size_t out_size)
{
	const char *section;
	size_t offset;
	size_t line_end;
	size_t line_len;
	int in_section;
	int found;
	const char *found_value;
	size_t found_len;
	int utf8_ok;
	int valid_url;
	int match;

	/* Rejects missing buffers, empty input, or documents larger than 64 KiB. */
	if (out == NULL || out_size == 0U)
		return EINVAL;
	out[0] = '\0';
	if (data == NULL || size == 0U)
		return EINVAL;
	if (size > APPS_URL_FILE_MAX)
		return EFBIG;

	/* Entire document must be NUL-free valid UTF-8 so later matching stays well-defined. */
	utf8_ok = apps_valid_utf8((const unsigned char *)data, size);
	if (utf8_ok == 0)
		return EINVAL;

	/* Strips an optional leading UTF-8 BOM before scanning INI section lines. */
	if (size >= 3U &&
	    (unsigned char)data[0] == 0xefU &&
	    (unsigned char)data[1] == 0xbbU &&
	    (unsigned char)data[2] == 0xbfU) {
		data += 3;
		size -= 3U;
	}
	if (size == 0U)
		return EINVAL;

	/* Scans lines looking for a single URL= key inside [InternetShortcut]. */
	section = "[InternetShortcut]";
	in_section = 0;
	found = 0;
	found_value = NULL;
	found_len = 0U;
	offset = 0U;
	while (offset < size) {
		line_end = offset;
		while (line_end < size && data[line_end] != '\n')
			line_end++;
		line_len = line_end - offset;
		if (line_len > 0U && data[offset + line_len - 1U] == '\r')
			line_len--;

		if (line_len > 0U && data[offset] == '[') {
			match = 0;
			if (line_len == strlen(section))
				match = apps_iequal(data + offset, section, line_len);
			in_section = match;
		} else if (in_section != 0 && line_len >= 4U) {
			match = apps_iequal(data + offset, "URL=", 4U);
			if (match != 0) {
				if (found != 0)
					return EINVAL;
				found = 1;
				found_value = data + offset + 4U;
				found_len = line_len - 4U;
			}
		}

		offset = line_end;
		if (offset < size && data[offset] == '\n')
			offset++;
	}

	/* Requires one URL= entry with an http: or https: destination free of unsafe bytes. */
	if (found == 0 || found_value == NULL)
		return EINVAL;
	valid_url = apps_valid_url_value(found_value, found_len);
	if (valid_url == 0)
		return EINVAL;
	if (found_len + 1U > out_size)
		return ENAMETOOLONG;

	memcpy(out, found_value, found_len);
	out[found_len] = '\0';
	return 0;
}

/*
 * Reads a regular .url file up to 64 KiB and validates its web destination.
 */
int
fm_apps_read_url(
	const char *path,
	char *out,
	size_t out_size)
{
	struct stat status;
	char *buffer;
	size_t used;
	ssize_t got;
	int fd;
	int error;

	/* Opens the regular file without blocking on pipes or oversized payloads. */
	if (path == NULL || out == NULL || out_size == 0U)
		return EINVAL;
	out[0] = '\0';
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return errno;
	error = fstat(fd, &status);
	if (error != 0) {
		error = errno;
		close(fd);
		return error;
	}
	if (!S_ISREG(status.st_mode)) {
		close(fd);
		return EINVAL;
	}
	if (status.st_size > (off_t)APPS_URL_FILE_MAX) {
		close(fd);
		return EFBIG;
	}

	/* Reads one byte past the 64 KiB cap to detect files that grew after fstat. */
	buffer = malloc(APPS_URL_FILE_MAX + 1U);
	if (buffer == NULL) {
		close(fd);
		return ENOMEM;
	}
	used = 0U;
	while (used <= APPS_URL_FILE_MAX) {
		got = read(fd, buffer + used, APPS_URL_FILE_MAX + 1U - used);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			error = errno;
			free(buffer);
			close(fd);
			return error;
		}
		if (got == 0)
			break;
		used += (size_t)got;
	}
	close(fd);

	/* Parses and validates the bounded document before releasing the read buffer. */
	error = fm_apps_parse_url(buffer, used, out, out_size);
	free(buffer);
	return error;
}

/* Compares two ASCII strings case-insensitively across length bytes. */
static int
apps_iequal(
	const char *left,
	const char *right,
	size_t length)
{
	size_t index;
	unsigned char a;
	unsigned char b;

	for (index = 0U; index < length; index++) {
		a = (unsigned char)left[index];
		b = (unsigned char)right[index];
		if (a >= 'A' && a <= 'Z')
			a = (unsigned char)(a - 'A' + 'a');
		if (b >= 'A' && b <= 'Z')
			b = (unsigned char)(b - 'A' + 'a');
		if (a != b)
			return 0;
	}
	return 1;
}

/* Validates that bytes contain no NUL bytes and only well-formed UTF-8 sequences. */
static int
apps_valid_utf8(
	const unsigned char *bytes,
	size_t length)
{
	size_t index;
	unsigned char lead;

	index = 0U;
	while (index < length) {
		lead = bytes[index];
		if (lead == 0U)
			return 0;
		if (lead < 0x80U) {
			index++;
			continue;
		}
		if (lead >= 0xc2U && lead <= 0xdfU) {
			if (index + 1U >= length || (bytes[index + 1U] & 0xc0U) != 0x80U)
				return 0;
			index += 2U;
			continue;
		}
		if (lead == 0xe0U) {
			if (index + 2U >= length ||
			    bytes[index + 1U] < 0xa0U || bytes[index + 1U] > 0xbfU ||
			    (bytes[index + 2U] & 0xc0U) != 0x80U)
				return 0;
			index += 3U;
			continue;
		}
		if ((lead >= 0xe1U && lead <= 0xecU) || (lead >= 0xeeU && lead <= 0xefU)) {
			if (index + 2U >= length ||
			    (bytes[index + 1U] & 0xc0U) != 0x80U ||
			    (bytes[index + 2U] & 0xc0U) != 0x80U)
				return 0;
			index += 3U;
			continue;
		}
		if (lead == 0xedU) {
			if (index + 2U >= length ||
			    bytes[index + 1U] < 0x80U || bytes[index + 1U] > 0x9fU ||
			    (bytes[index + 2U] & 0xc0U) != 0x80U)
				return 0;
			index += 3U;
			continue;
		}
		if (lead == 0xf0U) {
			if (index + 3U >= length ||
			    bytes[index + 1U] < 0x90U || bytes[index + 1U] > 0xbfU ||
			    (bytes[index + 2U] & 0xc0U) != 0x80U ||
			    (bytes[index + 3U] & 0xc0U) != 0x80U)
				return 0;
			index += 4U;
			continue;
		}
		if (lead >= 0xf1U && lead <= 0xf3U) {
			if (index + 3U >= length ||
			    (bytes[index + 1U] & 0xc0U) != 0x80U ||
			    (bytes[index + 2U] & 0xc0U) != 0x80U ||
			    (bytes[index + 3U] & 0xc0U) != 0x80U)
				return 0;
			index += 4U;
			continue;
		}
		if (lead == 0xf4U) {
			if (index + 3U >= length ||
			    bytes[index + 1U] < 0x80U || bytes[index + 1U] > 0x8fU ||
			    (bytes[index + 2U] & 0xc0U) != 0x80U ||
			    (bytes[index + 3U] & 0xc0U) != 0x80U)
				return 0;
			index += 4U;
			continue;
		}
		return 0;
	}
	return 1;
}

/* Validates an extracted URL: non-empty http:// or https:// without leading '-', whitespace, or control bytes. */
static int
apps_valid_url_value(
	const char *value,
	size_t length)
{
	size_t prefix;
	size_t index;
	unsigned char ch;

	/* Rejects empty strings and flag-like leading hyphens. */
	if (length == 0U || value[0] == '-')
		return 0;

	/* Rejects ASCII control characters, whitespace, and DEL anywhere in the URL. */
	for (index = 0U; index < length; index++) {
		ch = (unsigned char)value[index];
		if (ch <= 0x20U || ch == 0x7fU)
			return 0;
	}

	/* Permits only http:// or https:// with a non-empty authority component. */
	prefix = 0U;
	if (length > 8U && apps_iequal(value, "https://", 8U) != 0)
		prefix = 8U;
	else if (length > 7U && apps_iequal(value, "http://", 7U) != 0)
		prefix = 7U;
	else
		return 0;

	ch = (unsigned char)value[prefix];
	if (ch == '/' || ch == '?' || ch == '#')
		return 0;

	return 1;
}

/*
 * Starts a program with its arguments apart from the file manager, as a
 * launch does (a new window of this program writes its log where this one
 * does).
 *
 * Returns 0, or the error of a start that failed.
 */
int
fm_apps_spawn(
	char *const arguments[])
{
	struct kl_launch_options options;
	int error;

	/* The program, on its way apart from the file manager. */
	memset(&options, 0, sizeof(options));
	options.argv = (const char *const *)arguments;
	options.from = apps_window;
	error = kl_launch(apps_app, &options);
	if (error != 0)
		return error;
	fm_log("SPAWN program=%s", arguments[0]);

	/* Succeeded: the program is on its way. */
	return 0;
}

/*
 * Makes a way the default for one type: the desktop's setting
 * files.open-with.<type> takes the way's name and command.
 *
 * Returns 0, or an errno value (EINVAL for a type or a way the setting
 * cannot hold, ENOENT without a home) with the default as it was.
 */
int
fm_apps_set_default(
	const char *type,
	const struct ow_way *opener)
{
	int error;

	/* Sets the type's setting to the way. */
	error = ow_choose(type, opener);

	/* The log line the tests read. */
	fm_log("DEFAULT set type=%s app=%s error=%d", type, opener->name, error);

	/* Reports why the default could not be changed. */
	if (error != 0)
		return error;

	/* Succeeded: the way opens the type from now on. */
	return 0;
}

/*
 * Gives one type back to the system's default: the setting of the type
 * goes back to having no way (the user's own list stays as it is).
 *
 * Returns 0, or an errno value with the default as it was.
 */
int
fm_apps_clear_default(
	const char *type)
{
	int error;

	/* Puts the type's setting back at its default. */
	error = ow_choose(type, NULL);

	/* The log line the tests read. */
	fm_log("DEFAULT clear type=%s error=%d", type, error);

	/* Reports why the default could not be given back. */
	if (error != 0)
		return error;

	/* Succeeded: the type opens with the system's default again. */
	return 0;
}

/*
 * Tells whether the user chose a way for a type: 1 when the desktop's
 * setting of the type holds one, 0 when not.
 */
int
fm_apps_has_default(
	const char *type)
{
	struct ow_way chosen;
	int error;

	/* Reads the type's chosen way; without one the user chose none. */
	error = ow_choice(type, &chosen);
	if (error != 0)
		return 0;

	/* The user chose one. */
	return 1;
}

/* Tells whether a file is a program to run: it may run, and its type is a program's or a script's. */
static int
apps_is_program(
	const struct fm_mime *mime,
	mode_t mode)
{
	int regular;
	int differs;

	/* A file whose mode does not let it run is no program. */
	regular = S_ISREG(mode);
	if (regular == 0)
		return 0;
	if ((mode & 0111) == 0)
		return 0;

	/* A program's type. */
	differs = strcmp(mime->type, APPS_PROGRAM_TYPE);
	if (differs == 0)
		return 1;

	/* A script's type. */
	differs = strcmp(mime->type, APPS_SCRIPT_TYPE);
	if (differs == 0)
		return 1;

	/* Any other type -- a video, a picture -- opens as what it is, whatever its x bits. */
	return 0;
}

/*
 * Tells whether a program opens windows of its own: an ELF program that
 * links the Wayland or the X client library, so it needs no terminal.  A file that cannot
 * be read, or that is no ELF program of 64 bits, is taken for one that
 * does not, and runs in a terminal as before.
 */
static int
apps_opens_windows(
	const char *path)
{
	int descriptor;
	int windows;

	/* The file. */
	descriptor = open(path, O_RDONLY);
	if (descriptor < 0)
		return 0;

	/* What it links. */
	windows = apps_elf_needs_window(descriptor);
	(void)close(descriptor);

	/* Reports what the program links. */
	return windows;
}

/*
 * Reads an ELF program's libraries (its DT_NEEDED names) and tells whether
 * one of them is a window system's client library.  Only a 64-bit
 * little-endian ELF file is read; each table is read within a bound.
 */
static int
apps_elf_needs_window(
	int descriptor)
{
	unsigned char header[64];
	unsigned char headers[APPS_ELF_HEADERS * 56U];
	unsigned char dynamic[APPS_ELF_DYNAMIC * 16U];
	unsigned char *strings;
	uint64_t needed[APPS_ELF_DYNAMIC];
	uint64_t header_offset;
	uint64_t dynamic_offset;
	uint64_t dynamic_size;
	uint64_t strings_address;
	uint64_t strings_offset;
	uint64_t strings_size;
	uint64_t tag;
	uint64_t type;
	unsigned header_count;
	unsigned header_size;
	unsigned needed_count;
	unsigned entries;
	unsigned index;
	int windows;
	int differs;
	int error;

	/* The ELF header: the magic, 64 bits (class 2), little-endian (data 1). */
	error = apps_read_at(descriptor, 0U, header, sizeof(header));
	if (error != 0)
		return 0;
	differs = memcmp(header, "\177ELF", 4U);
	if (differs != 0)
		return 0;
	if (header[4] != 2U || header[5] != 1U)
		return 0;

	/* The program headers, each of the 56 bytes of ELF64. */
	header_offset = apps_le(header + 0x20U, 8U);
	header_size = (unsigned)apps_le(header + 0x36U, 2U);
	header_count = (unsigned)apps_le(header + 0x38U, 2U);
	if (header_size != 56U || header_count == 0U || header_count > APPS_ELF_HEADERS)
		return 0;
	error = apps_read_at(descriptor, header_offset, headers, (size_t)header_count * 56U);
	if (error != 0)
		return 0;

	/* The dynamic segment (PT_DYNAMIC, 2); a program without one links nothing. */
	dynamic_offset = 0U;
	dynamic_size = 0U;
	for (index = 0; index < header_count; index++) {
		type = apps_le(headers + index * 56U, 4U);
		if (type != 2U)
			continue;
		dynamic_offset = apps_le(headers + index * 56U + 8U, 8U);
		dynamic_size = apps_le(headers + index * 56U + 32U, 8U);
		break;
	}
	if (dynamic_size == 0U)
		return 0;

	/* The dynamic entries, 16 bytes each, as many as are read. */
	entries = (unsigned)(dynamic_size / 16U);
	if (entries > APPS_ELF_DYNAMIC)
		entries = APPS_ELF_DYNAMIC;
	error = apps_read_at(descriptor, dynamic_offset, dynamic, (size_t)entries * 16U);
	if (error != 0)
		return 0;

	/* The libraries' names (DT_NEEDED, 1) and the string table (DT_STRTAB, 5; DT_STRSZ, 10), until DT_NULL. */
	needed_count = 0;
	strings_address = 0U;
	strings_size = 0U;
	for (index = 0; index < entries; index++) {
		tag = apps_le(dynamic + index * 16U, 8U);
		if (tag == 0U)
			break;
		if (tag == 1U) {
			needed[needed_count] = apps_le(dynamic + index * 16U + 8U, 8U);
			needed_count++;
		} else if (tag == 5U) {
			strings_address = apps_le(dynamic + index * 16U + 8U, 8U);
		} else if (tag == 10U) {
			strings_size = apps_le(dynamic + index * 16U + 8U, 8U);
		}
	}
	if (needed_count == 0U || strings_size == 0U)
		return 0;
	if (strings_size > APPS_ELF_STRINGS)
		strings_size = APPS_ELF_STRINGS;

	/* The string table, found in the file through the loaded segment that holds its address. */
	error = apps_elf_file_offset(headers, header_count, strings_address, &strings_offset);
	if (error != 0)
		return 0;
	strings = malloc((size_t)strings_size + 1U);
	if (strings == NULL)
		return 0;
	error = apps_read_at(descriptor, strings_offset, strings, (size_t)strings_size);
	if (error != 0) {
		free(strings);
		return 0;
	}
	strings[strings_size] = '\0';

	/* A library of a window system among the names, with any version after it ("libwayland-client.so.0" on Linux). */
	windows = 0;
	for (index = 0; index < needed_count && windows == 0; index++) {
		if (needed[index] >= strings_size)
			continue;
		differs = strncmp((const char *)strings + needed[index], APPS_WAYLAND_LIBRARY, strlen(APPS_WAYLAND_LIBRARY));
		if (differs == 0)
			windows = 1;
		differs = strncmp((const char *)strings + needed[index], APPS_X_LIBRARY, strlen(APPS_X_LIBRARY));
		if (differs == 0)
			windows = 1;
	}
	free(strings);

	/* Reports whether the program links a window system's library. */
	return windows;
}

/* Finds where an address of a program lies in its file, through the loaded segment (PT_LOAD, 1) that holds it; returns 0 or -1. */
static int
apps_elf_file_offset(
	const unsigned char *headers,
	unsigned count,
	uint64_t address,
	uint64_t *offset)
{
	const unsigned char *entry;
	uint64_t type;
	uint64_t segment_offset;
	uint64_t segment_address;
	uint64_t segment_size;
	unsigned index;

	/* Each loaded segment, for the one that holds the address in its file bytes. */
	for (index = 0; index < count; index++) {
		entry = headers + index * 56U;
		type = apps_le(entry, 4U);
		if (type != 1U)
			continue;
		segment_offset = apps_le(entry + 8U, 8U);
		segment_address = apps_le(entry + 16U, 8U);
		segment_size = apps_le(entry + 32U, 8U);
		if (address < segment_address)
			continue;
		if (address - segment_address >= segment_size)
			continue;
		*offset = segment_offset + (address - segment_address);
		return 0;
	}

	/* No loaded segment holds it. */
	return -1;
}

/* Reads bytes at an offset of a file, all of them; returns 0, or -1 for a short or failed read. */
static int
apps_read_at(
	int descriptor,
	uint64_t offset,
	void *buffer,
	size_t length)
{
	ssize_t got;

	/* The offset must be one the file can be read at. */
	if (offset > (uint64_t)0x7fffffffffffffffULL)
		return -1;

	/* The bytes, in one read. */
	got = pread(descriptor, buffer, length, (off_t)offset);
	if (got < 0)
		return -1;
	if ((size_t)got != length)
		return -1;

	/* Succeeded: the bytes are read. */
	return 0;
}

/* Reads a little-endian number of a width of bytes (2, 4 or 8). */
static uint64_t
apps_le(
	const unsigned char *bytes,
	unsigned width)
{
	uint64_t value;
	unsigned index;

	/* The bytes, the last the most significant. */
	value = 0U;
	for (index = width; index > 0U; index--)
		value = (value << 8) | bytes[index - 1U];

	/* Reports the number. */
	return value;
}

/*
 * Writes a command with each %f replaced by the path quoted for the shell
 * (the path added at the end when there is none); returns 0 or
 * ENAMETOOLONG.
 */
static int
apps_expand(
	const char *command,
	const char *path,
	char *expanded,
	size_t size)
{
	char quoted[4 * FM_PATH_MAX];
	size_t length;
	size_t done;
	int placed;
	int error;

	/* The path, quoted once for all the places it goes. */
	error = apps_quote(path, quoted, sizeof(quoted));
	if (error != 0)
		return error;
	length = strlen(quoted);

	/* The command, character by character, the path where %f is. */
	done = 0;
	placed = 0;
	while (*command != '\0') {
		if (command[0] == '%' && command[1] == 'f') {
			if (done + length >= size)
				return ENAMETOOLONG;
			memcpy(expanded + done, quoted, length);
			done += length;
			command += 2;
			placed = 1;
			continue;
		}

		/* Any other character is kept. */
		if (done + 1U >= size)
			return ENAMETOOLONG;
		expanded[done] = *command;
		done++;
		command++;
	}

	/* A command without %f takes the path at its end. */
	if (placed == 0) {
		if (done + 1U + length >= size)
			return ENAMETOOLONG;
		expanded[done] = ' ';
		memcpy(expanded + done + 1U, quoted, length);
		done += 1U + length;
	}

	/* Succeeded: the command ends there. */
	expanded[done] = '\0';
	return 0;
}

/* Quotes a path for the shell: in single quotes, each single quote written as '\''; returns 0 or ENAMETOOLONG. */
static int
apps_quote(
	const char *path,
	char *quoted,
	size_t size)
{
	size_t done;

	/* The opening quote. */
	if (size < 3U)
		return ENAMETOOLONG;
	quoted[0] = '\'';
	done = 1;

	/* Each character; a single quote closes the quote, is escaped, and opens it again. */
	while (*path != '\0') {
		if (done + 5U >= size)
			return ENAMETOOLONG;
		if (*path == '\'') {
			memcpy(quoted + done, "'\\''", 4);
			done += 4;
		} else {
			quoted[done] = *path;
			done++;
		}

		/* The next character. */
		path++;
	}

	/* The closing quote. */
	quoted[done] = '\'';
	quoted[done + 1U] = '\0';

	/* Succeeded: the path is quoted. */
	return 0;
}
