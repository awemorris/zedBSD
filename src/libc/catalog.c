/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include "include/libc/nl_types.h"
#include "include/libc/catalog-format.h"
#include "src/libc/nlspath.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/*
 * The path catopen searches when NLSPATH is absent, ignored or has no
 * catalog.
 *
 * XSH catopen leaves this path to the implementation.  A host test replaces it
 * with -DCATALOG_DEFAULT_PATH to point at a fixture directory.
 */
#ifndef CATALOG_DEFAULT_PATH
#define CATALOG_DEFAULT_PATH "/usr/share/nls/%L/%N.cat:/usr/share/nls/%N/%L"
#endif

struct __nl_catalog {
	unsigned char *data;
	size_t size;
	uint32_t count;
	uint32_t entries;
};

static int
range_valid(size_t size, uint32_t offset, uint32_t length)
{
	return offset <= size && length <= size - offset;
}

static int
catalog_valid(struct __nl_catalog *catalog)
{
	const unsigned char *data = catalog->data;
	uint32_t strings;
	uint32_t total;
	uint32_t index;
	uint32_t previous_set = 0;
	uint32_t previous_message = 0;

	if (catalog->size < KERN_CATALOG_HEADER_SIZE ||
	    memcmp(data, KERN_CATALOG_MAGIC, KERN_CATALOG_MAGIC_SIZE) !=
		0 ||
	    kern_catalog_get32(data + 8U) != KERN_CATALOG_VERSION ||
	    kern_catalog_get32(data + 12U) != KERN_CATALOG_HEADER_SIZE)
		return 0;
	catalog->count = kern_catalog_get32(data + 16U);
	catalog->entries = kern_catalog_get32(data + 20U);
	strings = kern_catalog_get32(data + 24U);
	if (catalog->count > UINT32_MAX / KERN_CATALOG_ENTRY_SIZE ||
	    !range_valid(catalog->size, catalog->entries,
			 catalog->count * KERN_CATALOG_ENTRY_SIZE) ||
	    strings <
		catalog->entries + catalog->count * KERN_CATALOG_ENTRY_SIZE ||
	    strings > catalog->size)
		return 0;
	total = (uint32_t)catalog->size;
	if ((size_t)total != catalog->size)
		return 0;
	for (index = 0; index < catalog->count; index++) {
		const unsigned char *entry =
		    data + catalog->entries + index * KERN_CATALOG_ENTRY_SIZE;
		uint32_t set = kern_catalog_get32(entry);
		uint32_t message = kern_catalog_get32(entry + 4U);
		uint32_t offset = kern_catalog_get32(entry + 8U);
		uint32_t length = kern_catalog_get32(entry + 12U);

		if (set == 0 || message == 0 || offset < strings ||
		    length == UINT32_MAX ||
		    !range_valid(total, offset, length + 1U) ||
		    data[offset + length] != '\0' ||
		    (index != 0 &&
		     (set < previous_set ||
		      (set == previous_set && message <= previous_message))))
			return 0;
		previous_set = set;
		previous_message = message;
	}
	return 1;
}

static nl_catd
catalog_load(const char *path)
{
	struct __nl_catalog *catalog;
	off_t end;
	size_t done = 0;
	int descriptor;

	descriptor = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (descriptor < 0)
		return (nl_catd)-1;
	end = lseek(descriptor, 0, SEEK_END);
	if (end < 0 || (uint64_t)end > UINT32_MAX ||
	    lseek(descriptor, 0, SEEK_SET) != 0) {
		(void)close(descriptor);
		errno = EINVAL;
		return (nl_catd)-1;
	}
	catalog = calloc(1, sizeof(*catalog));
	if (catalog == NULL) {
		(void)close(descriptor);
		return (nl_catd)-1;
	}
	catalog->size = (size_t)end;
	catalog->data = malloc(catalog->size != 0 ? catalog->size : 1U);
	if (catalog->data == NULL)
		goto failed;
	while (done < catalog->size) {
		ssize_t count = read(descriptor, catalog->data + done,
				     catalog->size - done);

		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0)
			goto invalid;
		done += (size_t)count;
	}
	if (close(descriptor) != 0) {
		descriptor = -1;
		goto failed;
	}
	descriptor = -1;
	if (!catalog_valid(catalog))
		goto invalid;
	return catalog;

invalid:
	errno = EINVAL;
failed:
	if (descriptor >= 0)
		(void)close(descriptor);
	free(catalog->data);
	free(catalog);
	return (nl_catd)-1;
}

/*
 * Opens the message catalog a pathname names, for the walk over the templates
 * of NLSPATH.
 *
 * Accepts the pathname, so the walk stops, when it names a valid catalog; a
 * file that cannot be read or is not a catalog is passed over.
 */
static int
catalog_try_path(const char *path, void *context)
{
	nl_catd *found = context;
	nl_catd catalog;

	/* Loads the catalog the pathname names. */
	catalog = catalog_load(path);
	if (catalog == (nl_catd)-1)
		return 0;

	/* Hands the catalog to catopen, which stops the walk. */
	*found = catalog;

	/* Accepted: this template names a valid catalog. */
	return 1;
}

/*
 * Opens a message catalog.
 *
 * A name with a '/' is a pathname.  Any other name is looked for in the
 * templates of NLSPATH, which a process run with privileges does not see, and
 * then in the default path.
 *
 * POSIX.1-2024 XSH catopen, XBD 8.1, XBD 8.2 (NLSPATH).
 */
nl_catd
catopen(const char *name, int flag)
{
	nl_catd catalog;
	const char *locale;
	const char *value;
	const char *slash;
	int found;

	/* Refuses a missing name. */
	if (name == NULL) {
		errno = EINVAL;
		return (nl_catd)-1;
	}

	/* An empty name names no catalog (XSH catopen, ERRORS). */
	if (*name == '\0') {
		errno = ENOENT;
		return (nl_catd)-1;
	}

	/* A name with a '/' is the pathname of the catalog. */
	slash = strchr(name, '/');
	if (slash != NULL) {
		catalog = catalog_load(name);

		/* Reports the catalog of the pathname, or why there is none. */
		return catalog;
	}

	/* Picks the locale of %L: the messages locale or the LANG variable. */
	if (flag == NL_CAT_LOCALE)
		locale = setlocale(LC_MESSAGES, NULL);
	else
		locale = getenv("LANG");

	/* A missing locale is left undefined, so %L expands to nothing. */
	if (locale != NULL && *locale == '\0')
		locale = NULL;

	/* Looks in the templates of NLSPATH, which an empty value counts for. */
	catalog = (nl_catd)-1;
	value = secure_getenv("NLSPATH");
	if (value != NULL) {
		found = __zed_nlspath_search(value, name, locale,
					     catalog_try_path, &catalog);
		if (found)
			return catalog;
	}

	/* Falls back to the default path when NLSPATH named no catalog. */
	found = __zed_nlspath_search(CATALOG_DEFAULT_PATH, name, locale,
				     catalog_try_path, &catalog);
	if (found)
		return catalog;

	/* Neither NLSPATH nor the default path has the catalog. */
	errno = ENOENT;
	return (nl_catd)-1;
}

char *
catgets(nl_catd catalog, int set, int message, const char *fallback)
{
	uint32_t low = 0;
	uint32_t high;

	if (catalog == NULL || catalog == (nl_catd)-1 || set <= 0 ||
	    message <= 0) {
		errno = EBADF;
		return (char *)fallback;
	}
	high = catalog->count;
	while (low < high) {
		uint32_t middle = low + (high - low) / 2U;
		const unsigned char *entry = catalog->data + catalog->entries +
					     middle * KERN_CATALOG_ENTRY_SIZE;
		uint32_t entry_set = kern_catalog_get32(entry);
		uint32_t entry_message = kern_catalog_get32(entry + 4U);

		if (entry_set < (uint32_t)set ||
		    (entry_set == (uint32_t)set &&
		     entry_message < (uint32_t)message))
			low = middle + 1U;
		else
			high = middle;
	}
	if (low < catalog->count) {
		const unsigned char *entry = catalog->data + catalog->entries +
					     low * KERN_CATALOG_ENTRY_SIZE;

		if (kern_catalog_get32(entry) == (uint32_t)set &&
		    kern_catalog_get32(entry + 4U) == (uint32_t)message)
			return (char *)catalog->data +
			       kern_catalog_get32(entry + 8U);
	}
	errno = ENOMSG;
	return (char *)fallback;
}

int
catclose(nl_catd catalog)
{
	if (catalog == NULL || catalog == (nl_catd)-1) {
		errno = EBADF;
		return -1;
	}
	free(catalog->data);
	free(catalog);
	return 0;
}
