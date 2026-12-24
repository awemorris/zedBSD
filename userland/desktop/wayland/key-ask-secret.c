/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PIN's field (key-ask-secret.h).  It uses libc alone, so the host
 * tests run it by itself.
 */

#include "userland/desktop/wayland/key-ask-secret.h"

#include <errno.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

/* The page's size when the system does not tell it. */
#define SECRET_PAGE_FALLBACK	4096L

/* The page, held to the end of the process, and how many characters it holds. */
static char *secret_page;
static unsigned secret_length;

static void secret_zero(unsigned from, unsigned count);

/*
 * Makes the field ready and empty: the page is mapped and locked the first
 * time only.  A page that cannot be locked is used still, and the log says
 * so.  Returns 0, or an errno value when no page could be mapped.
 */
int
kwl_key_secret_open(
	void)
{
	void *page;
	long size;
	int status;
	int error;

	/* Mapped already: emptied. */
	if (secret_page != NULL) {
		kwl_key_secret_wipe();
		return 0;
	}

	/* One page of the process's own. */
	size = sysconf(_SC_PAGESIZE);
	if (size <= (long)KWL_KEY_SECRET_MAX)
		size = SECRET_PAGE_FALLBACK;

	/* A page that could not be had keeps the error. */
	page = mmap(NULL, (size_t)size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (page == MAP_FAILED) {
		error = errno;
		return error;
	}

	/*
	 * Kept in memory, so that the PIN is not written to swap.  Refused, as at the limit of locked memory, the field
	 * is used all the same: a sign-in that cannot be done costs more, and the PIN is zeroed right after its use.
	 */
	status = mlock(page, (size_t)size);
	if (status != 0)
		printf("KWL KEYASK mlock error=%d\n", errno);

	/* Succeeded: an empty field. */
	secret_page = page;
	secret_length = 0U;
	return 0;
}

/* Zeroes every byte the field can hold and empties it. */
void
kwl_key_secret_wipe(
	void)
{
	/* The whole field, not the length alone, whatever was typed before. */
	if (secret_page != NULL)
		secret_zero(0U, KWL_KEY_SECRET_MAX + 1U);

	/* Nothing is held now. */
	secret_length = 0U;
}

/* Adds one character: 1 taken, 0 not (no page, full, or not printable ASCII). */
int
kwl_key_secret_add(
	char character)
{
	unsigned char code;

	/* Only the printable ASCII a PIN is typed with. */
	code = (unsigned char)character;
	if (code < 0x20U || code > 0x7eU)
		return 0;

	/* Only while there is room. */
	if (secret_page == NULL || secret_length >= KWL_KEY_SECRET_MAX)
		return 0;

	/* Succeeded: the character, and the NUL after it. */
	secret_page[secret_length] = character;
	secret_length++;
	secret_page[secret_length] = '\0';
	return 1;
}

/* Takes the last character back and zeroes its place. */
void
kwl_key_secret_erase(
	void)
{
	/* Nothing typed. */
	if (secret_length == 0U)
		return;

	/* The last character goes where it lay. */
	secret_length--;
	secret_zero(secret_length, 1U);
}

/* Gives how many characters the field holds. */
unsigned
kwl_key_secret_length(
	void)
{
	return secret_length;
}

/* Gives the field's text, for handing to the keys alone. */
const char *
kwl_key_secret_text(
	void)
{
	/* A field never opened holds nothing. */
	if (secret_page == NULL)
		return "";

	/* Gives the page. */
	return secret_page;
}

/* Writes zeroes through a volatile pointer, so that the writes are never dropped as dead. */
static void
secret_zero(
	unsigned from,
	unsigned count)
{
	volatile unsigned char *bytes;
	unsigned index;

	/* Byte by byte. */
	bytes = (volatile unsigned char *)secret_page;
	for (index = 0U; index < count; index++)
		bytes[from + index] = 0U;
}
