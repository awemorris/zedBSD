/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * C/POSIX and C.UTF-8 locale core
 */

#include "src/libc/stdio-internal.h"
#include "src/libc/locale-collate.h"
#include "src/libc/locale-ctype.h"
#include "src/libc/locale-db.h"
#include "src/libc/nlspath.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <langinfo.h>
#include <libintl.h>
#include <limits.h>
#include <locale.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

#define LOCALE_COMPOSITE_LENGTH 768U

/*
 * The name is a locale name, or the composite of the six categories' names
 * that newlocale makes when the categories differ.
 */
struct __locale {
	struct zed_locale_record *categories[6];
	char name[LOCALE_COMPOSITE_LENGTH];
	unsigned allocated;
	unsigned used;
};

static struct __locale locale_c;
static struct __locale locale_utf8;
static struct __locale *global_category[6] = {&locale_c, &locale_c, &locale_c,
					      &locale_c, &locale_c, &locale_c};
static volatile uint32_t locale_lock_word;
static mbstate_t bootstrap_states[4];

#define LOCALE_CATEGORY_COUNT 6U
#define NAMED_LOCALE_COUNT 16U
#define DOMAIN_BINDING_COUNT 16U
#define DOMAIN_CODESET_LENGTH 64U
#define MESSAGE_CATALOG_COUNT 16U
#define PLURAL_NODE_COUNT 64U
#define PLURAL_DEPTH_LIMIT 24U
#define LANGUAGE_LENGTH 1024U
#define LOCALE_NAME_LENGTH 64U
#define MISSING_CATALOG_COUNT 32U
#define MISSING_CATALOG_LENGTH 256U

struct domain_binding {
	char name[TEXTDOMAIN_MAX + 1U];
	char directory[PATH_MAX + 1U];
	char codeset[DOMAIN_CODESET_LENGTH];
	unsigned used;
	unsigned directory_set;
	unsigned codeset_set;
};

enum plural_operation {
	PLURAL_VARIABLE,
	PLURAL_NUMBER,
	PLURAL_NOT,
	PLURAL_MULTIPLY,
	PLURAL_DIVIDE,
	PLURAL_REMAINDER,
	PLURAL_ADD,
	PLURAL_SUBTRACT,
	PLURAL_LESS,
	PLURAL_GREATER,
	PLURAL_LESS_EQUAL,
	PLURAL_GREATER_EQUAL,
	PLURAL_EQUAL,
	PLURAL_NOT_EQUAL,
	PLURAL_AND,
	PLURAL_OR,
	PLURAL_CONDITIONAL
};

/*
 * One node of a plural expression.
 *
 * The operands are indexes of other nodes.  An expression is a tree that
 * lives in the node array of its catalog, so it needs no allocation.
 */
struct plural_node {
	unsigned long value;
	uint8_t operation;
	uint8_t first;
	uint8_t second;
	uint8_t third;
};

struct plural_parser {
	const char *cursor;
	struct plural_node *nodes;
	unsigned count;
	unsigned depth;
	int failed;
};

struct message_catalog {
	char path[PATH_MAX + 1U];
	struct plural_node plural_nodes[PLURAL_NODE_COUNT];
	unsigned long plural_forms;
	unsigned plural_root;
	unsigned plural_valid;
	unsigned char *data;
	size_t size;
	uint32_t strings;
	uint32_t originals;
	uint32_t translations;
	unsigned swapped;
	unsigned used;
};

/*
 * The parts of a locale name that the conversions of an NLSPATH template
 * take.
 *
 * One instance is built for a single expansion and points into the locale
 * name it was made from, so it lives no longer than that name.  A locale name
 * that is not defined gives empty parts, which is what XBD 8.2 asks of a
 * conversion with no value.
 */
struct nlspath_parts {
	const char *whole;
	size_t whole_length;
	const char *language;
	size_t language_length;
	const char *territory;
	size_t territory_length;
	const char *codeset;
	size_t codeset_length;
};

/*
 * What the walk over the templates of NLSPATH is looking for in a gettext
 * lookup, and what it found.
 *
 * It is made by message_lookup_nlspath for one lookup and handed to
 * nlspath_try_catalog through the context of __zed_nlspath_search.
 */
struct nlspath_lookup {
	const char *identifier;
	unsigned long int number;
	int plural;
	const char *translated;
};

static char global_locale_composite[LOCALE_COMPOSITE_LENGTH];
static struct __locale named_locales[NAMED_LOCALE_COUNT];
static struct domain_binding domain_bindings[DOMAIN_BINDING_COUNT];
static struct message_catalog message_catalogs[MESSAGE_CATALOG_COUNT];
static char current_textdomain[TEXTDOMAIN_MAX + 1U] = "messages";
static char default_locale_directory[] = "/usr/share/locale";

/*
 * The paths of the catalogs that were not there.
 *
 * A lookup does not open such a path again, so a program that has no
 * catalog for its locale does not try the same files for every message.
 * Only an absolute path the open refused with ENOENT or ENOTDIR and that fits
 * is kept; an empty entry is free.  locale_lock protects the entries, and a
 * successful setlocale and a bindtextdomain that names a directory empty
 * them all.
 */
static char missing_catalogs[MISSING_CATALOG_COUNT][MISSING_CATALOG_LENGTH];

/*
 * The entry of missing_catalogs that the next path takes: the oldest one is
 * replaced when all are used.  locale_lock protects it.
 */
static unsigned missing_catalog_next;

/*
 * Counts the times the entries of missing_catalogs were emptied, so that a
 * lookup that began before the last one does not add its path.  locale_lock
 * protects it.
 */
static unsigned missing_catalog_generation;

extern const void *__pthread_locale_exchange(const void *, int)
    __attribute__((weak));
extern void *__pthread_mbstate(unsigned) __attribute__((weak));
extern void __pthread_cancel_point(void) __attribute__((weak));

/*
 * The locale of the one thread of a program without the thread library.
 *
 * It is used only when pthread.c is not linked, where the program has a single
 * thread and no lock is needed.  NULL means the thread uses the global locale.
 */
static const void *locale_thread_value;

static const void *thread_locale_exchange(const void *replacement, int change);
static void nlspath_split_locale(const char *locale, struct nlspath_parts *parts);
static int nlspath_append(char *result, size_t capacity, size_t *used, const char *text, size_t text_length);
static int nlspath_try_catalog(const char *path, void *context);
static int message_lookup_nlspath(const char *domain, const char *locale_name, const char *identifier, unsigned long int number, int plural, const char **translated);
static int missing_catalog_known_locked(const char *path);
static void missing_catalog_add(const char *path, unsigned generation);
static void missing_catalog_forget_locked(void);

static void
locale_cancel_point(void)
{
	if (__pthread_cancel_point != NULL)
		__pthread_cancel_point();
}
extern char *getenv(const char *) __attribute__((weak));

static void
locale_lock(void)
{
	while (__atomic_exchange_n(&locale_lock_word, 1U, __ATOMIC_ACQUIRE) !=
	       0)
		;
}

static void
locale_unlock(void)
{
	__atomic_store_n(&locale_lock_word, 0U, __ATOMIC_RELEASE);
}

static void
locale_initialize(void)
{
	unsigned index;

	if (locale_c.used)
		return;
	locale_lock();
	if (!locale_c.used) {
		(void)strcpy(locale_c.name, "C");
		(void)strcpy(locale_utf8.name, "C.UTF-8");
		for (index = 0; index < LOCALE_CATEGORY_COUNT; index++) {
			locale_c.categories[index] =
			    zed_locale_record_load("C");
			locale_utf8.categories[index] =
			    zed_locale_record_load("C.UTF-8");
		}
		locale_c.used = 1;
		locale_utf8.used = 1;
	}
	locale_unlock();
}

static struct __locale *
locale_category(struct __locale *locale, unsigned category)
{
	struct zed_locale_record *record = locale->categories[category];
	unsigned index;

	if (locale == &locale_c || locale == &locale_utf8)
		return locale;
	/* A built-in record is not in named_locales; it names itself. */
	if (record == locale_c.categories[category])
		return &locale_c;
	if (record == locale_utf8.categories[category])
		return &locale_utf8;
	for (index = 0; index < NAMED_LOCALE_COUNT; index++)
		if (named_locales[index].used &&
		    named_locales[index].categories[category] == record &&
		    named_locales[index].categories[0] == record &&
		    named_locales[index].categories[1] == record &&
		    named_locales[index].categories[2] == record &&
		    named_locales[index].categories[3] == record &&
		    named_locales[index].categories[4] == record &&
		    named_locales[index].categories[5] == record)
			return &named_locales[index];
	return locale;
}

static struct __locale *
locale_named(const char *name)
{
	struct zed_locale_record *record;
	struct __locale *result = NULL;
	unsigned index;

	locale_initialize();
	if (name == NULL)
		return NULL;
	/* An empty name is resolved by locale_environment, not here. */
	if (name[0] == '\0') {
		errno = ENOENT;
		return NULL;
	}
	if (!strcmp(name, "C") || !strcmp(name, "POSIX"))
		return &locale_c;
	if (zed_locale_name_is_c_utf8(name) || !strcmp(name, "UTF-8"))
		return &locale_utf8;
	record = zed_locale_record_load(name);
	if (record == NULL)
		return NULL;
	locale_lock();
	for (index = 0; index < NAMED_LOCALE_COUNT; index++)
		if (named_locales[index].used &&
		    named_locales[index].categories[0] == record) {
			result = &named_locales[index];
			break;
		}
	if (result == NULL)
		for (index = 0; index < NAMED_LOCALE_COUNT; index++)
			if (!named_locales[index].used) {
				unsigned category;

				result = &named_locales[index];
				memset(result, 0, sizeof(*result));
				for (category = 0;
				     category < LOCALE_CATEGORY_COUNT;
				     category++)
					result->categories[category] = record;
				(void)snprintf(result->name,
					       sizeof(result->name), "%s",
					       name);
				result->used = 1;
				break;
			}
	locale_unlock();
	if (result == NULL)
		errno = ENOMEM;
	return result;
}

/*
 * Writes the name that stands for the six categories NAMES, and returns the
 * name of the first when a single name stands for all of them.
 *
 * The name of a category can be a path, so the slash that separates the six
 * names, and the backslash that quotes, are quoted by a backslash inside a
 * name.  A longest composite is six names of 63 bytes that are all quoted,
 * five slashes and a terminator, 762 bytes.
 *
 * The same name for all of the categories is returned as it is when it has no
 * slash or it is an absolute path.  A name that begins with a slash is not
 * read as a composite, as the first of the six names would be empty.  A
 * relative path with a slash would be read as a composite of the same name,
 * so it is written as a composite.
 */
static const char *
locale_composite_format(char *dest,
			const char *const names[LOCALE_CATEGORY_COUNT])
{
	const char *source;
	unsigned index;

	for (index = 1; index < LOCALE_CATEGORY_COUNT; index++)
		if (strcmp(names[index], names[0]) != 0)
			break;
	if (index == LOCALE_CATEGORY_COUNT &&
	    (strchr(names[0], '/') == NULL || names[0][0] == '/'))
		return names[0];
	for (index = 0; index < LOCALE_CATEGORY_COUNT; index++) {
		for (source = names[index]; *source != '\0'; source++) {
			if (*source == '/' || *source == '\\')
				*dest++ = '\\';
			*dest++ = *source;
		}
		if (index + 1U != LOCALE_CATEGORY_COUNT)
			*dest++ = '/';
	}
	*dest = '\0';
	return NULL;
}

/* The variable that selects each category, in the order of LC_CTYPE.. */
static const char *const locale_variable_names[LOCALE_CATEGORY_COUNT] = {
    "LC_CTYPE", "LC_NUMERIC", "LC_TIME", "LC_COLLATE", "LC_MONETARY",
    "LC_MESSAGES"};

/* Returns the value of an environment variable, or NULL when it is unset or null. */
static const char *
locale_environment_value(const char *variable)
{
	const char *value;

	if (getenv == NULL)
		return NULL;
	value = getenv(variable);
	return value != NULL && value[0] != '\0' ? value : NULL;
}

/*
 * Returns the locale name that the environment selects for CATEGORY
 * (XBD 8.2): LC_ALL, then the variable of the category, then LANG, then
 * "C.UTF-8", the default this library chooses for an environment that names
 * no locale (XBD 7.2 lets it be any locale).  A program that does not call
 * setlocale stays in the POSIX locale.  A variable that is unset or null is
 * skipped.  When LC_ALL is set the variable of the category is not read.
 */
static const char *
locale_environment_name(unsigned category)
{
	const char *value;

	value = locale_environment_value("LC_ALL");
	if (value == NULL)
		value = locale_environment_value(locale_variable_names[category]);
	if (value == NULL)
		value = locale_environment_value("LANG");
	return value != NULL ? value : "C.UTF-8";
}

/*
 * Resolves the categories in MASK from the environment into CATEGORIES.
 *
 * All of them are resolved before the caller changes anything, so one name
 * that is not supported fails the whole request.  The entries of CATEGORIES
 * outside MASK are not written.  Returns 0 on failure with errno set.
 */
static int
locale_environment(unsigned mask,
		   struct __locale *categories[LOCALE_CATEGORY_COUNT])
{
	unsigned category;

	for (category = 0; category < LOCALE_CATEGORY_COUNT; category++) {
		if ((mask & (1U << category)) == 0)
			continue;
		categories[category] =
		    locale_named(locale_environment_name(category));
		if (categories[category] == NULL) {
			errno = ENOENT;
			return 0;
		}
	}
	return 1;
}

static char *
global_locale_name(void)
{
	const char *names[LOCALE_CATEGORY_COUNT];
	const char *single;
	unsigned index;

	locale_initialize();
	locale_lock();
	for (index = 0; index < LOCALE_CATEGORY_COUNT; index++)
		names[index] = global_category[index]->name;
	single = locale_composite_format(global_locale_composite, names);
	locale_unlock();
	if (single != NULL)
		return global_category[0]->name;
	return global_locale_composite;
}

static int
locale_composite_parse(const char *name,
		       struct __locale *categories[LOCALE_CATEGORY_COUNT])
{
	const char *end = name;
	unsigned i;

	for (i = 0; i < LOCALE_CATEGORY_COUNT; i++) {
		char component[64];
		size_t length = 0;

		while (*end != '\0' && *end != '/') {
			if (*end == '\\' && *++end == '\0')
				return 0;
			if (length + 1U >= sizeof(component))
				return 0;
			component[length++] = *end++;
		}
		if (length == 0)
			return 0;
		component[length] = '\0';
		categories[i] = locale_named(component);
		if (categories[i] == NULL)
			return 0;
		if (i + 1U == LOCALE_CATEGORY_COUNT)
			return *end == '\0';
		if (*end != '/')
			return 0;
		end++;
	}
	return 0;
}

/*
 * Reads the calling thread's locale, and replaces it when CHANGE is set.
 *
 * The thread library keeps the locale of each thread when it is linked.
 * Without it the program has one thread, whose locale is a single variable
 * and needs no lock.
 */
static const void *
thread_locale_exchange(
	const void *replacement,
	int change)
{
	const void *previous;

	/* Uses the thread library's per-thread locale when it is linked. */
	if (__pthread_locale_exchange != NULL)
		return __pthread_locale_exchange(replacement, change);

	/* The one thread of the program keeps its locale in a variable. */
	previous = locale_thread_value;
	if (change)
		locale_thread_value = replacement;

	return previous;
}

static struct __locale *
effective_locale(void)
{
	const void *local;

	local = thread_locale_exchange(NULL, 0);
	locale_initialize();
	return local != NULL
		   ? locale_category((struct __locale *)local, LC_CTYPE)
		   : __atomic_load_n(&global_category[LC_CTYPE],
				     __ATOMIC_ACQUIRE);
}

static struct __locale *
effective_locale_category(int category)
{
	const void *local;

	locale_initialize();
	local = thread_locale_exchange(NULL, 0);
	return local != NULL ? locale_category((struct __locale *)local,
					       (unsigned)category)
			     : __atomic_load_n(&global_category[category],
					       __ATOMIC_ACQUIRE);
}

char *
setlocale(int category, const char *name)
{
	struct __locale *categories[LOCALE_CATEGORY_COUNT];
	struct __locale *locale;
	unsigned first, last, i;

	locale_initialize();
	if (category < LC_CTYPE || category > LC_ALL) {
		errno = EINVAL;
		return NULL;
	}
	first = category == LC_ALL ? 0U : (unsigned)category;
	last = category == LC_ALL ? LOCALE_CATEGORY_COUNT : first + 1U;
	if (name == NULL) {
		if (category == LC_ALL)
			return global_locale_name();
		locale =
		    __atomic_load_n(&global_category[first], __ATOMIC_ACQUIRE);
		return (char *)locale->name;
	}
	if (name[0] == '\0') {
		unsigned mask = category == LC_ALL ? LC_ALL_MASK : 1U << first;

		if (!locale_environment(mask, categories))
			return NULL;
		locale_lock();
		for (i = first; i < last; i++)
			global_category[i] = categories[i];
		missing_catalog_forget_locked();
		locale_unlock();
		return category == LC_ALL ? global_locale_name()
					  : (char *)categories[first]->name;
	}
	if (category == LC_ALL && locale_composite_parse(name, categories)) {
		locale_lock();
		for (i = 0; i < LOCALE_CATEGORY_COUNT; i++)
			global_category[i] = categories[i];
		missing_catalog_forget_locked();
		locale_unlock();
		return global_locale_name();
	}
	locale = locale_named(name);
	if (locale == NULL) {
		errno = ENOENT;
		return NULL;
	}
	locale_lock();
	for (i = first; i < last; i++)
		global_category[i] = locale;
	missing_catalog_forget_locked();
	locale_unlock();
	return category == LC_ALL ? global_locale_name() : (char *)locale->name;
}

const char *
getlocalename_l(int category, locale_t locale)
{
	struct __locale *selected;

	if (category < LC_CTYPE || category > LC_ALL || locale == NULL) {
		errno = EINVAL;
		return NULL;
	}
	if (locale == LC_GLOBAL_LOCALE) {
		if (category == LC_ALL)
			return global_locale_name();
		selected = __atomic_load_n(&global_category[category],
					   __ATOMIC_ACQUIRE);
		return selected->name;
	}
	if (category == LC_ALL)
		return locale->name;
	return locale_category(locale, (unsigned)category)->name;
}

/*
 * Points LOCALE at the record of each category of SOURCES and names it with
 * the name that setlocale(LC_ALL, NULL) would give for those categories.
 *
 * A source may be LOCALE itself, so the names are read and the name is made
 * in a buffer of its own before LOCALE is written.
 */
static void
locale_compose(struct __locale *locale,
	       struct __locale *const sources[LOCALE_CATEGORY_COUNT])
{
	struct zed_locale_record *records[LOCALE_CATEGORY_COUNT];
	const char *names[LOCALE_CATEGORY_COUNT];
	char composite[LOCALE_COMPOSITE_LENGTH];
	const char *single;
	unsigned category;

	for (category = 0; category < LOCALE_CATEGORY_COUNT; category++) {
		records[category] = sources[category]->categories[category];
		names[category] = sources[category]->name;
	}
	single = locale_composite_format(composite, names);
	if (single != NULL)
		(void)snprintf(composite, sizeof(composite), "%s", single);
	for (category = 0; category < LOCALE_CATEGORY_COUNT; category++)
		locale->categories[category] = records[category];
	(void)snprintf(locale->name, sizeof(locale->name), "%s", composite);
}

locale_t
newlocale(int mask, const char *name, locale_t base)
{
	struct __locale *created;
	struct __locale *sources[LOCALE_CATEGORY_COUNT];
	struct __locale *parsed[LOCALE_CATEGORY_COUNT];
	struct __locale *wanted;
	unsigned bits;
	unsigned category;

	locale_initialize();
	if (mask < 0 || ((unsigned)mask & ~LC_ALL_MASK) != 0 || name == NULL ||
	    base == LC_GLOBAL_LOCALE) {
		errno = EINVAL;
		return NULL;
	}
	bits = (unsigned)mask;
	if (name[0] == '\0') {
		/* Only the categories in MASK are read from the environment. */
		if (!locale_environment(bits, sources))
			return NULL;
	} else if (locale_composite_parse(name, parsed)) {
		/* A name that setlocale(LC_ALL, NULL) gave: one per category. */
		for (category = 0; category < LOCALE_CATEGORY_COUNT; category++)
			if ((bits & (1U << category)) != 0)
				sources[category] = parsed[category];
	} else {
		wanted = locale_named(name);
		if (wanted == NULL) {
			errno = ENOENT;
			return NULL;
		}
		for (category = 0; category < LOCALE_CATEGORY_COUNT; category++)
			if ((bits & (1U << category)) != 0)
				sources[category] = wanted;
	}
	if (bits == 0)
		return base != NULL ? base : &locale_c;
	for (category = 0; category < LOCALE_CATEGORY_COUNT; category++)
		if ((bits & (1U << category)) == 0)
			sources[category] = base != NULL
					       ? locale_category(base, category)
					       : &locale_c;

	/* An object of the caller's is changed in place, so it is not lost. */
	if (base != NULL && base->allocated) {
		locale_compose(base, sources);
		return base;
	}
	for (category = 1; category < LOCALE_CATEGORY_COUNT; category++)
		if (sources[category] != sources[0])
			break;
	if (category == LOCALE_CATEGORY_COUNT)
		return sources[0];
	created = calloc(1, sizeof(*created));
	if (created == NULL)
		return NULL;
	locale_compose(created, sources);
	created->allocated = 1;
	created->used = 1;
	return created;
}

locale_t
duplocale(locale_t locale)
{
	struct __locale *copy;
	struct __locale *source;
	const char *names[LOCALE_CATEGORY_COUNT];
	const char *single;
	unsigned category;

	locale_initialize();
	if (locale == NULL) {
		errno = EINVAL;
		return NULL;
	}
	copy = calloc(1, sizeof(*copy));
	if (copy == NULL)
		return NULL;
	if (locale == LC_GLOBAL_LOCALE) {
		/*
		 * The copy is of the locale that setlocale sets, not of the
		 * calling thread's, and its six categories are read at once.
		 */
		locale_lock();
		for (category = 0; category < LOCALE_CATEGORY_COUNT; category++) {
			source = global_category[category];
			copy->categories[category] = source->categories[category];
			names[category] = source->name;
		}
		locale_unlock();
		/* The name is the one that setlocale(LC_ALL, NULL) gives. */
		single = locale_composite_format(copy->name, names);
		if (single != NULL)
			(void)snprintf(copy->name, sizeof(copy->name), "%s",
				       single);
	} else
		*copy = *locale;
	copy->allocated = 1;
	copy->used = 1;
	return copy;
}

void
freelocale(locale_t locale)
{
	if (locale != NULL && locale != LC_GLOBAL_LOCALE && locale->allocated)
		free(locale);
}

locale_t
uselocale(locale_t locale)
{
	const void *previous;

	previous = thread_locale_exchange(
	    locale == LC_GLOBAL_LOCALE ? NULL : locale, locale != NULL);
	return previous != NULL ? (locale_t)previous : LC_GLOBAL_LOCALE;
}

static struct domain_binding *
domain_binding_find_locked(const char *domainname)
{
	unsigned i;

	for (i = 0; i < DOMAIN_BINDING_COUNT; i++)
		if (domain_bindings[i].used &&
		    !strcmp(domain_bindings[i].name, domainname))
			return &domain_bindings[i];
	return NULL;
}

static struct domain_binding *
domain_binding_create_locked(const char *domainname)
{
	struct domain_binding *binding;
	unsigned i;

	binding = domain_binding_find_locked(domainname);
	if (binding != NULL)
		return binding;
	for (i = 0; i < DOMAIN_BINDING_COUNT; i++) {
		binding = &domain_bindings[i];
		if (!binding->used) {
			strcpy(binding->name, domainname);
			binding->used = 1;
			return binding;
		}
	}
	return NULL;
}

char *
bindtextdomain(const char *domainname, const char *dirname)
{
	struct domain_binding *binding;
	char *result;
	int saved_errno;

	locale_cancel_point();
	if (domainname == NULL || domainname[0] == '\0') {
		saved_errno = errno;
		errno = saved_errno;
		return NULL;
	}
	if (strlen(domainname) > TEXTDOMAIN_MAX) {
		errno = EINVAL;
		return NULL;
	}
	if (dirname != NULL && strlen(dirname) > PATH_MAX) {
		errno = ENAMETOOLONG;
		return NULL;
	}
	locale_lock();
	binding = domain_binding_find_locked(domainname);
	if (dirname == NULL) {
		result = binding != NULL && binding->directory_set
			     ? binding->directory
			     : default_locale_directory;
		locale_unlock();
		return result;
	}
	binding = domain_binding_create_locked(domainname);
	if (binding == NULL) {
		locale_unlock();
		errno = ENOMEM;
		return NULL;
	}
	strcpy(binding->directory, dirname);
	binding->directory_set = 1;
	result = binding->directory;
	missing_catalog_forget_locked();
	locale_unlock();
	return result;
}

char *
bind_textdomain_codeset(const char *domainname, const char *codeset)
{
	struct domain_binding *binding;
	char *result;
	int saved_errno;

	locale_cancel_point();
	if (domainname == NULL || domainname[0] == '\0') {
		saved_errno = errno;
		errno = saved_errno;
		return NULL;
	}
	if (strlen(domainname) > TEXTDOMAIN_MAX) {
		errno = EINVAL;
		return NULL;
	}
	if (codeset != NULL && strlen(codeset) >= DOMAIN_CODESET_LENGTH) {
		errno = EINVAL;
		return NULL;
	}
	locale_lock();
	binding = domain_binding_find_locked(domainname);
	if (codeset == NULL) {
		result = binding != NULL && binding->codeset_set
			     ? binding->codeset
			     : NULL;
		locale_unlock();
		return result;
	}
	binding = domain_binding_create_locked(domainname);
	if (binding == NULL) {
		locale_unlock();
		errno = ENOMEM;
		return NULL;
	}
	strcpy(binding->codeset, codeset);
	binding->codeset_set = 1;
	result = binding->codeset;
	locale_unlock();
	return result;
}

char *
textdomain(const char *domainname)
{
	char *result;

	locale_lock();
	if (domainname == NULL) {
		result = current_textdomain;
		locale_unlock();
		return result;
	}
	if (domainname[0] == '\0')
		domainname = "messages";
	if (strlen(domainname) > TEXTDOMAIN_MAX) {
		locale_unlock();
		errno = EINVAL;
		return NULL;
	}
	strcpy(current_textdomain, domainname);
	result = current_textdomain;
	locale_unlock();
	return result;
}

static uint32_t
catalog_word(const unsigned char *data, unsigned swapped)
{
	if (swapped)
		return (uint32_t)data[3] | (uint32_t)data[2] << 8 |
		       (uint32_t)data[1] << 16 | (uint32_t)data[0] << 24;
	return (uint32_t)data[0] | (uint32_t)data[1] << 8 |
	       (uint32_t)data[2] << 16 | (uint32_t)data[3] << 24;
}

static int
catalog_range_valid(size_t size, uint32_t offset, uint32_t count,
		    size_t element_size)
{
	return offset <= size && count <= (size - offset) / element_size;
}

static int
catalog_validate(struct message_catalog *catalog)
{
	const unsigned char *data = catalog->data;
	uint32_t magic, revision;
	uint32_t index;

	if (catalog->size < 28U)
		return 0;
	magic = catalog_word(data, 0);
	if (magic == 0x950412deU)
		catalog->swapped = 0;
	else if (magic == 0xde120495U)
		catalog->swapped = 1;
	else
		return 0;
	revision = catalog_word(data + 4U, catalog->swapped);
	if ((revision >> 16) > 1U)
		return 0;
	catalog->strings = catalog_word(data + 8U, catalog->swapped);
	catalog->originals = catalog_word(data + 12U, catalog->swapped);
	catalog->translations = catalog_word(data + 16U, catalog->swapped);
	if (!catalog_range_valid(catalog->size, catalog->originals,
				 catalog->strings, 8U) ||
	    !catalog_range_valid(catalog->size, catalog->translations,
				 catalog->strings, 8U))
		return 0;
	for (index = 0; index < catalog->strings; index++) {
		uint32_t original_length = catalog_word(
		    data + catalog->originals + index * 8U, catalog->swapped);
		uint32_t original_offset =
		    catalog_word(data + catalog->originals + index * 8U + 4U,
				 catalog->swapped);
		uint32_t translated_length =
		    catalog_word(data + catalog->translations + index * 8U,
				 catalog->swapped);
		uint32_t translated_offset =
		    catalog_word(data + catalog->translations + index * 8U + 4U,
				 catalog->swapped);

		if (!catalog_range_valid(catalog->size, original_offset,
					 original_length, 1U) ||
		    (size_t)original_offset + original_length >=
			catalog->size ||
		    data[original_offset + original_length] != 0 ||
		    !catalog_range_valid(catalog->size, translated_offset,
					 translated_length, 1U) ||
		    (size_t)translated_offset + translated_length >=
			catalog->size ||
		    data[translated_offset + translated_length] != 0)
			return 0;
	}
	return 1;
}

/*
 * Finds the entry of a message catalog whose original string is the given
 * identifier, and gives the translated strings of the entry.
 *
 * A plural entry's original is the singular and the plural identifier
 * separated by a null byte, and its translation is the forms separated the
 * same way; the identifier matches an original when it equals the original
 * or its first part.
 */
static int
catalog_entry(struct message_catalog *catalog, const char *identifier,
	      const char **translated, uint32_t *translated_length)
{
	const unsigned char *data = catalog->data;
	size_t identifier_length = strlen(identifier);
	uint32_t index;

	for (index = 0; index < catalog->strings; index++) {
		uint32_t length = catalog_word(
		    data + catalog->originals + index * 8U, catalog->swapped);
		uint32_t offset =
		    catalog_word(data + catalog->originals + index * 8U + 4U,
				 catalog->swapped);

		if (length < identifier_length ||
		    memcmp(data + offset, identifier, identifier_length) != 0 ||
		    (length != identifier_length &&
		     data[offset + identifier_length] != 0))
			continue;
		*translated_length =
		    catalog_word(data + catalog->translations + index * 8U,
				 catalog->swapped);
		*translated = (const char *)data +
			      catalog_word(data + catalog->translations +
					       index * 8U + 4U,
					   catalog->swapped);
		return 1;
	}
	return 0;
}

static void
plural_space(struct plural_parser *parser)
{
	while (*parser->cursor == ' ' || *parser->cursor == '\t')
		parser->cursor++;
}

static unsigned
plural_node_add(struct plural_parser *parser, unsigned operation,
		unsigned long value, unsigned first, unsigned second,
		unsigned third)
{
	struct plural_node *node;

	if (parser->count >= PLURAL_NODE_COUNT) {
		parser->failed = 1;
		return 0;
	}
	node = &parser->nodes[parser->count];
	node->operation = (uint8_t)operation;
	node->value = value;
	node->first = (uint8_t)first;
	node->second = (uint8_t)second;
	node->third = (uint8_t)third;
	return parser->count++;
}

static unsigned plural_conditional(struct plural_parser *parser);

static unsigned
plural_primary(struct plural_parser *parser)
{
	unsigned long value = 0;
	unsigned result;

	plural_space(parser);
	if (parser->failed || parser->depth >= PLURAL_DEPTH_LIMIT) {
		parser->failed = 1;
		return 0;
	}
	if (*parser->cursor == 'n') {
		parser->cursor++;
		return plural_node_add(parser, PLURAL_VARIABLE, 0, 0, 0, 0);
	}
	if (*parser->cursor == '(') {
		parser->cursor++;
		parser->depth++;
		result = plural_conditional(parser);
		parser->depth--;
		plural_space(parser);
		if (*parser->cursor != ')') {
			parser->failed = 1;
			return 0;
		}
		parser->cursor++;
		return result;
	}
	if (*parser->cursor < '0' || *parser->cursor > '9') {
		parser->failed = 1;
		return 0;
	}
	while (*parser->cursor >= '0' && *parser->cursor <= '9') {
		unsigned digit = (unsigned)(*parser->cursor - '0');

		if (value > (ULONG_MAX - digit) / 10UL) {
			parser->failed = 1;
			return 0;
		}
		value = value * 10UL + digit;
		parser->cursor++;
	}
	return plural_node_add(parser, PLURAL_NUMBER, value, 0, 0, 0);
}

static unsigned
plural_unary(struct plural_parser *parser)
{
	unsigned operand;

	plural_space(parser);
	if (*parser->cursor == '!' && parser->cursor[1] != '=') {
		parser->cursor++;
		if (parser->depth >= PLURAL_DEPTH_LIMIT) {
			parser->failed = 1;
			return 0;
		}
		parser->depth++;
		operand = plural_unary(parser);
		parser->depth--;
		return plural_node_add(parser, PLURAL_NOT, 0, operand, 0, 0);
	}
	return plural_primary(parser);
}

/*
 * Reads one binary operator at the cursor out of a table of operator
 * spellings and returns its operation, or -1 when the cursor is at none of
 * them.  A longer spelling is listed before a shorter one it starts with.
 */
static int
plural_operator(struct plural_parser *parser, const char *const *spellings,
		const uint8_t *operations)
{
	unsigned index;

	plural_space(parser);
	for (index = 0; spellings[index] != NULL; index++) {
		size_t length = strlen(spellings[index]);

		if (strncmp(parser->cursor, spellings[index], length) == 0) {
			parser->cursor += length;
			return operations[index];
		}
	}
	return -1;
}

static unsigned plural_level(struct plural_parser *parser, unsigned level);

static unsigned
plural_binary(struct plural_parser *parser, unsigned level,
	      const char *const *spellings, const uint8_t *operations)
{
	unsigned left = plural_level(parser, level + 1U);
	int operation;

	while (!parser->failed) {
		unsigned right;

		operation = plural_operator(parser, spellings, operations);
		if (operation < 0)
			break;
		right = plural_level(parser, level + 1U);
		left = plural_node_add(parser, (unsigned)operation, 0, left,
				       right, 0);
	}
	return left;
}

/*
 * Reads the operators of one precedence level of the expression of a plural
 * form, from the loosest binding level 0 (||) to the tightest level 5.
 */
static unsigned
plural_level(struct plural_parser *parser, unsigned level)
{
	static const char *const or_spellings[] = {"||", NULL};
	static const uint8_t or_operations[] = {PLURAL_OR};
	static const char *const and_spellings[] = {"&&", NULL};
	static const uint8_t and_operations[] = {PLURAL_AND};
	static const char *const equal_spellings[] = {"==", "!=", NULL};
	static const uint8_t equal_operations[] = {PLURAL_EQUAL,
						   PLURAL_NOT_EQUAL};
	static const char *const relation_spellings[] = {"<=", ">=", "<", ">",
							 NULL};
	static const uint8_t relation_operations[] = {
	    PLURAL_LESS_EQUAL, PLURAL_GREATER_EQUAL, PLURAL_LESS,
	    PLURAL_GREATER};
	static const char *const add_spellings[] = {"+", "-", NULL};
	static const uint8_t add_operations[] = {PLURAL_ADD, PLURAL_SUBTRACT};
	static const char *const multiply_spellings[] = {"*", "/", "%", NULL};
	static const uint8_t multiply_operations[] = {
	    PLURAL_MULTIPLY, PLURAL_DIVIDE, PLURAL_REMAINDER};

	switch (level) {
	case 0U:
		return plural_binary(parser, 0U, or_spellings, or_operations);
	case 1U:
		return plural_binary(parser, 1U, and_spellings, and_operations);
	case 2U:
		return plural_binary(parser, 2U, equal_spellings,
				     equal_operations);
	case 3U:
		return plural_binary(parser, 3U, relation_spellings,
				     relation_operations);
	case 4U:
		return plural_binary(parser, 4U, add_spellings, add_operations);
	case 5U:
		return plural_binary(parser, 5U, multiply_spellings,
				     multiply_operations);
	default:
		return plural_unary(parser);
	}
}

static unsigned
plural_conditional(struct plural_parser *parser)
{
	unsigned condition = plural_level(parser, 0U);
	unsigned yes, no;

	plural_space(parser);
	if (parser->failed || *parser->cursor != '?')
		return condition;
	parser->cursor++;
	if (parser->depth >= PLURAL_DEPTH_LIMIT) {
		parser->failed = 1;
		return 0;
	}
	parser->depth++;
	yes = plural_conditional(parser);
	plural_space(parser);
	if (*parser->cursor != ':') {
		parser->failed = 1;
		parser->depth--;
		return 0;
	}
	parser->cursor++;
	no = plural_conditional(parser);
	parser->depth--;
	return plural_node_add(parser, PLURAL_CONDITIONAL, 0, condition, yes,
			       no);
}

/*
 * Evaluates one node for the count n.  It gives 0 when the expression
 * divides by zero, and the value through the result.
 */
static int
plural_evaluate(const struct plural_node *nodes, unsigned index,
		unsigned long n, unsigned long *result)
{
	const struct plural_node *node = &nodes[index];
	unsigned long left, right;

	switch (node->operation) {
	case PLURAL_VARIABLE:
		*result = n;
		return 1;
	case PLURAL_NUMBER:
		*result = node->value;
		return 1;
	case PLURAL_NOT:
		if (!plural_evaluate(nodes, node->first, n, &left))
			return 0;
		*result = left == 0;
		return 1;
	case PLURAL_AND:
	case PLURAL_OR:
		if (!plural_evaluate(nodes, node->first, n, &left))
			return 0;
		if ((node->operation == PLURAL_AND) == (left == 0)) {
			*result = left != 0;
			return 1;
		}
		if (!plural_evaluate(nodes, node->second, n, &right))
			return 0;
		*result = right != 0;
		return 1;
	case PLURAL_CONDITIONAL:
		if (!plural_evaluate(nodes, node->first, n, &left))
			return 0;
		return plural_evaluate(nodes, left != 0 ? node->second
							: node->third,
				       n, result);
	default:
		break;
	}
	if (!plural_evaluate(nodes, node->first, n, &left) ||
	    !plural_evaluate(nodes, node->second, n, &right))
		return 0;
	switch (node->operation) {
	case PLURAL_MULTIPLY:
		*result = left * right;
		return 1;
	case PLURAL_DIVIDE:
	case PLURAL_REMAINDER:
		if (right == 0)
			return 0;
		*result = node->operation == PLURAL_DIVIDE ? left / right
							   : left % right;
		return 1;
	case PLURAL_ADD:
		*result = left + right;
		return 1;
	case PLURAL_SUBTRACT:
		*result = left - right;
		return 1;
	case PLURAL_LESS:
		*result = left < right;
		return 1;
	case PLURAL_GREATER:
		*result = left > right;
		return 1;
	case PLURAL_LESS_EQUAL:
		*result = left <= right;
		return 1;
	case PLURAL_GREATER_EQUAL:
		*result = left >= right;
		return 1;
	case PLURAL_EQUAL:
		*result = left == right;
		return 1;
	case PLURAL_NOT_EQUAL:
		*result = left != right;
		return 1;
	default:
		return 0;
	}
}

/*
 * Reads the Plural-Forms line of the header of a catalog, which is the
 * translation of the empty identifier, into the catalog.
 *
 * A catalog without the line, or with one that cannot be read, keeps the
 * rule of two forms where only 1 selects the first.
 */
static void
catalog_plural_load(struct message_catalog *catalog)
{
	static const char name[] = "Plural-Forms:";
	const char *header;
	uint32_t header_length;
	struct plural_parser parser;
	unsigned long forms = 0;
	unsigned root = 0;
	unsigned have_forms = 0, have_plural = 0;
	const char *line;

	catalog->plural_valid = 0;
	if (!catalog_entry(catalog, "", &header, &header_length))
		return;
	for (line = header; *line != '\0'; line++) {
		if (line != header && line[-1] != '\n')
			continue;
		if (strncmp(line, name, sizeof(name) - 1U) == 0)
			break;
	}
	if (*line == '\0')
		return;
	memset(&parser, 0, sizeof(parser));
	parser.cursor = line + sizeof(name) - 1U;
	parser.nodes = catalog->plural_nodes;
	for (;;) {
		plural_space(&parser);
		if (strncmp(parser.cursor, "nplurals", 8U) == 0) {
			parser.cursor += 8U;
			plural_space(&parser);
			if (*parser.cursor++ != '=')
				return;
			plural_space(&parser);
			if (*parser.cursor < '0' || *parser.cursor > '9')
				return;
			forms = 0;
			while (*parser.cursor >= '0' && *parser.cursor <= '9') {
				forms = forms * 10UL +
					(unsigned)(*parser.cursor++ - '0');
				if (forms > 1000UL)
					return;
			}
			have_forms = 1;
		} else if (strncmp(parser.cursor, "plural", 6U) == 0) {
			parser.cursor += 6U;
			plural_space(&parser);
			if (*parser.cursor++ != '=')
				return;
			parser.count = 0;
			root = plural_conditional(&parser);
			plural_space(&parser);
			if (parser.failed ||
			    (*parser.cursor != ';' && *parser.cursor != '\n' &&
			     *parser.cursor != '\0'))
				return;
			have_plural = 1;
		} else
			break;
		plural_space(&parser);
		if (*parser.cursor != ';')
			break;
		parser.cursor++;
	}
	if (!have_forms || !have_plural || forms == 0)
		return;
	catalog->plural_forms = forms;
	catalog->plural_root = root;
	catalog->plural_valid = 1;
}

/*
 * Gives the number of the form that the catalog selects for n.
 */
static unsigned long
catalog_plural_form(const struct message_catalog *catalog, unsigned long n)
{
	unsigned long form;

	if (catalog->plural_valid &&
	    plural_evaluate(catalog->plural_nodes, catalog->plural_root, n,
			    &form))
		return form < catalog->plural_forms ? form : 0UL;
	return n != 1UL ? 1UL : 0UL;
}

static struct message_catalog *
catalog_cached_locked(const char *path)
{
	unsigned index;

	for (index = 0; index < MESSAGE_CATALOG_COUNT; index++)
		if (message_catalogs[index].used &&
		    !strcmp(message_catalogs[index].path, path))
			return &message_catalogs[index];
	return NULL;
}

/* Reports whether an earlier lookup found nothing at a path; locale_lock is held. */
static int
missing_catalog_known_locked(
	const char *path)
{
	unsigned index;
	int compare;

	/* Looks at every entry; an empty one matches no path. */
	for (index = 0; index < MISSING_CATALOG_COUNT; index++) {
		compare = strcmp(missing_catalogs[index], path);
		if (compare == 0)
			return 1;
	}

	/* The path is not known to be missing. */
	return 0;
}

/*
 * Remembers that nothing was at a path, in place of the oldest entry.  The
 * generation is the one read before the open; after a later emptying the path
 * is not kept.
 */
static void
missing_catalog_add(
	const char *path,
	unsigned generation)
{
	size_t length;

	/* A relative path names another file after a chdir, so it is not kept. */
	if (path[0] != '/')
		return;

	/* A path too long to keep is opened again the next time. */
	length = strlen(path);
	if (length >= MISSING_CATALOG_LENGTH)
		return;

	/* Takes the next entry and moves on to the one after it. */
	locale_lock();

	if (generation == missing_catalog_generation) {
		memcpy(missing_catalogs[missing_catalog_next], path, length + 1U);
		missing_catalog_next = (missing_catalog_next + 1U) % MISSING_CATALOG_COUNT;
	}

	locale_unlock();
}

/* Forgets every missing path, so each is tried again; locale_lock is held. */
static void
missing_catalog_forget_locked(void)
{
	unsigned index;

	/* A lookup under way does not add what it did not find before this. */
	missing_catalog_generation++;

	/*
	 * The entries are taken from the first on, so an empty first one means
	 * there are none; writing them then would only dirty their pages in
	 * every program that calls setlocale.
	 */
	if (missing_catalogs[0][0] == '\0')
		return;

	/* Frees every entry and starts again from the first. */
	for (index = 0; index < MISSING_CATALOG_COUNT; index++)
		missing_catalogs[index][0] = '\0';
	missing_catalog_next = 0;
}

static struct message_catalog *
catalog_load(const char *path)
{
	struct message_catalog loaded;
	struct message_catalog *catalog;
	off_t end;
	ssize_t count;
	size_t done = 0;
	unsigned index;
	int descriptor;
	int missing;
	unsigned generation;

	/* Takes a loaded catalog, or learns that the path has none. */
	locale_lock();

	catalog = catalog_cached_locked(path);
	missing = missing_catalog_known_locked(path);
	generation = missing_catalog_generation;

	locale_unlock();

	/* A loaded catalog is used as it is. */
	if (catalog != NULL)
		return catalog;

	/* A path an earlier lookup found nothing at is not opened again. */
	if (missing)
		return NULL;

	/* Opens the file, remembering only a path that names nothing. */
	memset(&loaded, 0, sizeof(loaded));
	descriptor = open(path, O_RDONLY);
	if (descriptor < 0) {
		if (errno == ENOENT || errno == ENOTDIR)
			missing_catalog_add(path, generation);
		return NULL;
	}
	end = lseek(descriptor, 0, SEEK_END);
	if (end < 0 || (uint64_t)end > SIZE_MAX ||
	    lseek(descriptor, 0, SEEK_SET) != 0) {
		(void)close(descriptor);
		return NULL;
	}
	loaded.size = (size_t)end;
	loaded.data = malloc(loaded.size != 0 ? loaded.size : 1U);
	if (loaded.data == NULL) {
		(void)close(descriptor);
		return NULL;
	}
	while (done < loaded.size) {
		count =
		    read(descriptor, loaded.data + done, loaded.size - done);
		if (count <= 0) {
			free(loaded.data);
			(void)close(descriptor);
			return NULL;
		}
		done += (size_t)count;
	}
	if (close(descriptor) != 0 || !catalog_validate(&loaded)) {
		free(loaded.data);
		return NULL;
	}
	catalog_plural_load(&loaded);
	locale_lock();
	catalog = catalog_cached_locked(path);
	if (catalog != NULL) {
		locale_unlock();
		free(loaded.data);
		return catalog;
	}
	for (index = 0; index < MESSAGE_CATALOG_COUNT; index++) {
		if (!message_catalogs[index].used) {
			catalog = &message_catalogs[index];
			*catalog = loaded;
			strcpy(catalog->path, path);
			catalog->used = 1;
			locale_unlock();
			return catalog;
		}
	}
	locale_unlock();
	free(loaded.data);
	return NULL;
}

static struct __locale *
message_locale(int category, locale_t locale)
{
	const void *local;

	if (category < LC_CTYPE || category >= LC_ALL)
		return NULL;
	if (locale != LC_GLOBAL_LOCALE)
		return locale_category(locale, (unsigned)category);
	local = thread_locale_exchange(NULL, 0);
	if (local != NULL)
		return locale_category((struct __locale *)local,
				       (unsigned)category);
	return __atomic_load_n(&global_category[category], __ATOMIC_ACQUIRE);
}

static const char *const message_category_names[LOCALE_CATEGORY_COUNT] = {
    "LC_CTYPE", "LC_NUMERIC", "LC_TIME", "LC_COLLATE", "LC_MONETARY",
    "LC_MESSAGES"};

static int
locale_name_is_c(const char *name)
{
	return !strcmp(name, "C") || !strcmp(name, "POSIX");
}

/*
 * Builds dirname/localename/categoryname/textdomainname.mo.
 *
 * The trailing slashes of the directory of the domain are dropped.
 */
static int
message_catalog_path(char *path, size_t size, const char *domainname,
		     const char *category_name, const char *locale_name)
{
	struct domain_binding *binding;
	const char *directory;
	size_t directory_length;
	int length;

	locale_lock();
	binding = domain_binding_find_locked(domainname);
	directory = binding != NULL && binding->directory_set
			? binding->directory
			: default_locale_directory;
	directory_length = strlen(directory);
	while (directory_length != 0 && directory[directory_length - 1U] == '/')
		directory_length--;
	length = snprintf(path, size, "%.*s/%s/%s/%s.mo",
			  (int)directory_length, directory, locale_name,
			  category_name, domainname);
	locale_unlock();
	return length >= 0 && (size_t)length < size;
}

static const char *
catalog_translation(struct message_catalog *catalog, const char *identifier,
		    unsigned long int number, int plural)
{
	const char *translated;
	uint32_t translated_length;
	unsigned long form = 0;

	if (!catalog_entry(catalog, identifier, &translated,
			   &translated_length))
		return NULL;
	if (plural)
		form = catalog_plural_form(catalog, number);
	while (form != 0) {
		size_t current = strlen(translated) + 1U;

		if (current > translated_length)
			return NULL;
		translated += current;
		translated_length -= (uint32_t)current;
		form--;
	}
	return translated[0] != '\0' ? translated : NULL;
}

/*
 * Looks a message up in the catalogs of one locale name.
 *
 * The name is tried as it is, then with parts of it left out, the most
 * specific first and down to the language alone: a modifier counts for more
 * than a territory, and a territory for more than a codeset.  A name with no
 * language before its first dot, underscore or at sign, or with a slash, is
 * not a locale name.
 */
static const char *
message_lookup_name(const char *domain, const char *category_name,
		    const char *name, const char *identifier,
		    unsigned long int number, int plural)
{
	char language[LOCALE_NAME_LENGTH];
	const char *territory, *codeset, *modifier, *end;
	size_t language_length, territory_length, codeset_length,
	    modifier_length;
	unsigned present, mask;

	if (strchr(name, '/') != NULL)
		return NULL;
	end = name + strlen(name);
	modifier = strchr(name, '@');
	codeset = strchr(name, '.');
	if (modifier != NULL && codeset != NULL && codeset > modifier)
		codeset = NULL;
	territory = strchr(name, '_');
	if ((modifier != NULL && territory != NULL && territory > modifier) ||
	    (codeset != NULL && territory != NULL && territory > codeset))
		territory = NULL;
	language_length = (size_t)((territory != NULL   ? territory
				    : codeset != NULL   ? codeset
				    : modifier != NULL ? modifier
						       : end) -
				   name);
	territory_length =
	    territory == NULL
		? 0U
		: (size_t)((codeset != NULL   ? codeset
			    : modifier != NULL ? modifier
					       : end) -
			   territory);
	codeset_length =
	    codeset == NULL
		? 0U
		: (size_t)((modifier != NULL ? modifier : end) - codeset);
	modifier_length = modifier == NULL ? 0U : (size_t)(end - modifier);
	if (language_length == 0 || strlen(name) >= sizeof(language))
		return NULL;
	present = (codeset != NULL ? 1U : 0U) | (territory != NULL ? 2U : 0U) |
		  (modifier != NULL ? 4U : 0U);
	for (mask = present + 1U; mask-- != 0;) {
		struct message_catalog *catalog;
		char path[PATH_MAX + 1U];
		size_t length = language_length;

		if ((mask & ~present) != 0)
			continue;
		memcpy(language, name, language_length);
		if (mask & 2U) {
			memcpy(language + length, territory, territory_length);
			length += territory_length;
		}
		if (mask & 1U) {
			memcpy(language + length, codeset, codeset_length);
			length += codeset_length;
		}
		if (mask & 4U) {
			memcpy(language + length, modifier, modifier_length);
			length += modifier_length;
		}
		language[length] = '\0';
		if (!message_catalog_path(path, sizeof(path), domain,
					  category_name, language))
			continue;
		catalog = catalog_load(path);
		if (catalog != NULL) {
			const char *translated = catalog_translation(
			    catalog, identifier, number, plural);

			if (translated != NULL)
				return translated;
		}
	}
	return NULL;
}

/*
 * Splits a locale name into the parts the NLSPATH conversions take.
 *
 * A name that holds a slash, or whose language is empty (the name is empty or
 * starts with '_', '.' or '@'), is not a locale name, so every part comes
 * back empty.  Otherwise the language runs up to the first '_' or '.', the
 * territory from a '_' up to the next '.', and the codeset from the first '.'
 * on.  A modifier starts at the first '@', and a '_' or '.' behind it is part
 * of the modifier, not of the name.
 *
 * POSIX.1-2024 XBD 8.2 (NLSPATH).
 */
static void
nlspath_split_locale(const char *locale, struct nlspath_parts *parts)
{
	const char *slash;
	const char *modifier;
	const char *dot;
	const char *underscore;
	const char *language_end;
	const char *territory_end;
	size_t whole_length;

	/* Starts with every part empty, the value of an undefined conversion. */
	parts->whole = "";
	parts->whole_length = 0;
	parts->language = "";
	parts->language_length = 0;
	parts->territory = "";
	parts->territory_length = 0;
	parts->codeset = "";
	parts->codeset_length = 0;

	/* No locale is defined when none was given. */
	if (locale == NULL)
		return;

	/* A name with a slash would leave the directory the template names. */
	slash = strchr(locale, '/');
	if (slash != NULL)
		return;

	/* A name with no language in front is not a locale name either. */
	if (locale[0] == '\0' || locale[0] == '_' || locale[0] == '.' ||
	    locale[0] == '@')
		return;

	/* The whole name is what %L takes, modifier included. */
	whole_length = strlen(locale);
	parts->whole = locale;
	parts->whole_length = whole_length;

	/* Finds where the modifier starts; only the text before it is split. */
	modifier = strchr(locale, '@');
	if (modifier == NULL)
		modifier = locale + whole_length;

	/* Finds the first '.' and the first '_' in front of the modifier. */
	dot = memchr(locale, '.', (size_t)(modifier - locale));
	underscore = memchr(locale, '_', (size_t)(modifier - locale));

	/* A '_' behind the '.' belongs to the codeset, not to a territory. */
	if (underscore != NULL && dot != NULL && underscore > dot)
		underscore = NULL;

	/* The language ends where the territory or the codeset begins. */
	if (underscore != NULL)
		language_end = underscore;
	else if (dot != NULL)
		language_end = dot;
	else
		language_end = modifier;

	/* Takes the language, which is at least one byte long. */
	parts->language = locale;
	parts->language_length = (size_t)(language_end - locale);

	/* The territory runs from the '_' to the '.' or to the modifier. */
	if (underscore != NULL) {
		if (dot != NULL)
			territory_end = dot;
		else
			territory_end = modifier;

		/* Takes the territory, which may be empty (as in "de_"). */
		parts->territory = underscore + 1;
		parts->territory_length =
		    (size_t)(territory_end - (underscore + 1));
	}

	/* The codeset runs from the '.' to the modifier. */
	if (dot != NULL) {
		parts->codeset = dot + 1;
		parts->codeset_length = (size_t)(modifier - (dot + 1));
	}
}

/*
 * Appends text to the pathname being built, if it still fits with the null
 * byte that ends it.
 *
 * Reports 0 and leaves the pathname as it was when it does not fit.
 */
static int
nlspath_append(char *result, size_t capacity, size_t *used, const char *text,
	       size_t text_length)
{
	/* Refuses text that would take the room of the ending null byte. */
	if (text_length >= capacity - *used)
		return 0;

	/* Copies the text behind what was built. */
	memcpy(result + *used, text, text_length);
	*used += text_length;

	/* Succeeded: the text is part of the pathname. */
	return 1;
}

/*
 * Expands one template of NLSPATH into a pathname.
 *
 * The conversions are those of XBD 8.2: %N is the name, %L the locale name
 * and %l, %t and %c its language, territory and codeset.  The contract is in
 * nlspath.h.
 *
 * POSIX.1-2024 XBD 8.2 (NLSPATH).
 */
int
__zed_nlspath_expand(char *result, size_t capacity, const char *template,
		     size_t length, const char *name, const char *locale)
{
	struct nlspath_parts parts;
	const char *text;
	size_t text_length;
	size_t used;
	size_t index;
	int fits;
	char conversion;

	/* An empty template is the same as "%N". */
	if (length == 0) {
		template = "%N";
		length = 2;
	}

	/* Splits the locale name once for every conversion that needs it. */
	nlspath_split_locale(locale, &parts);

	/* Copies the template, replacing each conversion by its value. */
	used = 0;
	index = 0;
	while (index < length) {
		text = template + index;
		text_length = 1;
		index++;

		/*
		 * A '%' with a character behind it starts a conversion; one
		 * that ends the template stays as it is.
		 */
		if (text[0] == '%' && index < length) {
			conversion = template[index];
			index++;
			if (conversion == 'N') {
				text = name;
				text_length = strlen(name);
			} else if (conversion == 'L') {
				text = parts.whole;
				text_length = parts.whole_length;
			} else if (conversion == 'l') {
				text = parts.language;
				text_length = parts.language_length;
			} else if (conversion == 't') {
				text = parts.territory;
				text_length = parts.territory_length;
			} else if (conversion == 'c') {
				text = parts.codeset;
				text_length = parts.codeset_length;
			} else if (conversion == '%') {
				/* "%%" is one '%'. */
				text_length = 1;
			} else {
				/* Any other conversion is copied as it is. */
				text_length = 2;
			}
		}

		/* Stops when the pathname outgrows the room it has. */
		fits = nlspath_append(result, capacity, &used, text,
				      text_length);
		if (!fits)
			return 0;
	}

	/* Ends the pathname. */
	result[used] = '\0';

	/* Succeeded: result holds the pathname of the template. */
	return 1;
}

/*
 * Offers the pathname of each template of an NLSPATH value in turn.
 *
 * The walk stops at the first template try_path accepts.  A template whose
 * pathname does not fit in PATH_MAX is passed over.  The contract is in
 * nlspath.h.
 *
 * POSIX.1-2024 XBD 8.2 (NLSPATH), XSH catopen, XSH gettext.
 */
int
__zed_nlspath_search(const char *templates, const char *name,
		     const char *locale,
		     int (*try_path)(const char *path, void *context),
		     void *context)
{
	char path[PATH_MAX + 1U];
	const char *begin;
	const char *end;
	size_t length;
	int fits;
	int stopped;

	/* Visits each template, from the first to the last. */
	begin = templates;
	for (;;) {
		end = strchr(begin, ':');
		if (end != NULL)
			length = (size_t)(end - begin);
		else
			length = strlen(begin);

		/* Expands the template into the pathname it names. */
		fits = __zed_nlspath_expand(path, sizeof(path), begin, length,
					    name, locale);

		/* Offers the pathname, unless the template did not fit. */
		if (fits) {
			stopped = try_path(path, context);
			if (stopped != 0)
				return stopped;
		}

		/* Stops after the last template. */
		if (end == NULL)
			break;

		/* Goes on to the template behind the colon. */
		begin = end + 1;
	}

	/* Every template was offered and none was accepted. */
	return 0;
}

/*
 * Loads the message catalog a pathname names and looks the message up in it.
 *
 * Accepts the pathname, so the walk stops, when it names a valid catalog,
 * whether or not the catalog translates the message; a file that cannot be
 * read or is not a catalog is passed over (XSH gettext, XBD 8.2).
 */
static int
nlspath_try_catalog(const char *path, void *context)
{
	struct nlspath_lookup *lookup = context;
	struct message_catalog *catalog;

	/* Loads the catalog, or takes it from the cache. */
	catalog = catalog_load(path);
	if (catalog == NULL)
		return 0;

	/* Looks the message up; no translation leaves it to the caller. */
	lookup->translated = catalog_translation(
	    catalog, lookup->identifier, lookup->number, lookup->plural);

	/* Accepted: the first valid catalog decides the lookup. */
	return 1;
}

/*
 * Looks a message up in the catalogs the templates of NLSPATH name.
 *
 * This is the first step of the order of XSH gettext.  It does nothing when
 * NLSPATH is absent, empty, or ignored because the process runs with
 * privileges (XBD 8.1).  When a template names a valid catalog the lookup is
 * decided there: *translated is the translation, or NULL when the catalog
 * has none, and the caller must not try another source.
 *
 * Reports 1 when a catalog decided the lookup and 0 when the caller goes on.
 *
 * POSIX.1-2024 XSH gettext, XBD 8.1, XBD 8.2 (NLSPATH).
 */
static int
message_lookup_nlspath(const char *domain, const char *locale_name,
		       const char *identifier, unsigned long int number,
		       int plural, const char **translated)
{
	struct nlspath_lookup lookup;
	const char *value;
	int decided;

	/* Reads NLSPATH, which a program run with privileges does not see. */
	value = secure_getenv("NLSPATH");
	if (value == NULL)
		return 0;

	/* An empty NLSPATH is the same as none for gettext. */
	if (value[0] == '\0')
		return 0;

	/* Walks the templates until one names a valid catalog. */
	lookup.identifier = identifier;
	lookup.number = number;
	lookup.plural = plural;
	lookup.translated = NULL;
	decided = __zed_nlspath_search(value, domain, locale_name,
				       nlspath_try_catalog, &lookup);
	if (!decided)
		return 0;

	/* Hands the translation, if there is one, to the caller. */
	*translated = lookup.translated;

	/* Decided: no later source may change the answer. */
	return 1;
}

/*
 * Looks a message up for the locale of a category: the templates of NLSPATH
 * first, then the names of LANGUAGE, then the locale itself.
 *
 * LANGUAGE is not used when the locale is C or POSIX, and a C or POSIX name
 * in it ends the search without a translation.
 */
static const char *
message_lookup(const char *domain, int category, const char *locale_name,
	       const char *identifier, unsigned long int number, int plural)
{
	const char *category_name = message_category_names[category];
	const char *list = NULL;
	const char *translated;
	char languages[LANGUAGE_LENGTH];
	int decided;

	if (locale_name_is_c(locale_name))
		return NULL;

	/*
	 * NLSPATH comes first; a catalog it names decides the lookup, with or
	 * without a translation.
	 */
	decided = message_lookup_nlspath(domain, locale_name, identifier,
					 number, plural, &translated);
	if (decided)
		return translated;

	if (getenv != NULL)
		list = getenv("LANGUAGE");
	if (list != NULL && list[0] != '\0' &&
	    strlen(list) < sizeof(languages)) {
		char *entry, *next;

		strcpy(languages, list);
		for (entry = languages; entry != NULL; entry = next) {
			next = strchr(entry, ':');
			if (next != NULL)
				*next++ = '\0';
			if (entry[0] == '\0')
				continue;
			if (locale_name_is_c(entry))
				return NULL;
			translated = message_lookup_name(
			    domain, category_name, entry, identifier, number,
			    plural);
			if (translated != NULL)
				return translated;
		}
	}
	return message_lookup_name(domain, category_name, locale_name,
				   identifier, number, plural);
}

static char *
message_translate(const char *domainname, const char *identifier,
		  const char *plural_identifier, unsigned long int number,
		  int category, locale_t locale)
{
	struct __locale *selected;
	const char *translated;
	char domain[TEXTDOMAIN_MAX + 1U];
	char locale_name[LOCALE_NAME_LENGTH];
	int saved_errno = errno;

	locale_cancel_point();
	locale_initialize();
	selected = message_locale(category, locale);
	if (selected == NULL || identifier == NULL)
		goto fallback;
	locale_lock();
	strcpy(locale_name, selected->name);
	if (domainname == NULL)
		strcpy(domain, current_textdomain);
	else if (strlen(domainname) <= TEXTDOMAIN_MAX)
		strcpy(domain, domainname);
	else
		domain[0] = '\0';
	locale_unlock();
	if (domain[0] == '\0')
		goto fallback;
	translated = message_lookup(domain, category, locale_name, identifier,
				    number, plural_identifier != NULL);
	if (translated != NULL) {
		errno = saved_errno;
		return (char *)translated;
	}
fallback:
	errno = saved_errno;
	return (char *)(number == 1 || plural_identifier == NULL
			    ? identifier
			    : plural_identifier);
}

char *
dcgettext_l(const char *domainname, const char *msgid, int category,
	    locale_t locale)
{
	return message_translate(domainname, msgid, NULL, 1, category, locale);
}

char *
dcgettext(const char *domainname, const char *msgid, int category)
{
	return dcgettext_l(domainname, msgid, category, LC_GLOBAL_LOCALE);
}

char *
dgettext(const char *domainname, const char *msgid)
{
	return dcgettext(domainname, msgid, LC_MESSAGES);
}

char *
dgettext_l(const char *domainname, const char *msgid, locale_t locale)
{
	return dcgettext_l(domainname, msgid, LC_MESSAGES, locale);
}

char *
gettext(const char *msgid)
{
	return dgettext(NULL, msgid);
}

char *
gettext_l(const char *msgid, locale_t locale)
{
	return dgettext_l(NULL, msgid, locale);
}

char *
dcngettext_l(const char *domainname, const char *msgid1, const char *msgid2,
	     unsigned long int n, int category, locale_t locale)
{
	return message_translate(domainname, msgid1, msgid2, n, category,
				 locale);
}

char *
dcngettext(const char *domainname, const char *msgid1, const char *msgid2,
	   unsigned long int n, int category)
{
	return dcngettext_l(domainname, msgid1, msgid2, n, category,
			    LC_GLOBAL_LOCALE);
}

char *
dngettext(const char *domainname, const char *msgid1, const char *msgid2,
	  unsigned long int n)
{
	return dcngettext(domainname, msgid1, msgid2, n, LC_MESSAGES);
}

char *
dngettext_l(const char *domainname, const char *msgid1, const char *msgid2,
	    unsigned long int n, locale_t locale)
{
	return dcngettext_l(domainname, msgid1, msgid2, n, LC_MESSAGES, locale);
}

char *
ngettext(const char *msgid1, const char *msgid2, unsigned long int n)
{
	return dngettext(NULL, msgid1, msgid2, n);
}

char *
ngettext_l(const char *msgid1, const char *msgid2, unsigned long int n,
	   locale_t locale)
{
	return dngettext_l(NULL, msgid1, msgid2, n, locale);
}

/*
 * Finds the LC_CTYPE record of a locale.
 *
 * NULL stands for the locale the calling thread uses, and LC_GLOBAL_LOCALE
 * for the global locale.  Returns NULL when the locale has no such record.
 */
struct zed_locale_record *
__zed_locale_ctype_record(locale_t locale)
{
	struct __locale *selected;

	/* Picks the locale whose record is wanted. */
	if (locale == NULL) {
		selected = effective_locale();
	} else if (locale == LC_GLOBAL_LOCALE) {
		locale_initialize();
		selected = __atomic_load_n(&global_category[LC_CTYPE],
					   __ATOMIC_ACQUIRE);
	} else {
		selected = locale;
	}

	/* Succeeded: the character class record of the locale. */
	return selected->categories[LC_CTYPE];
}

/*
 * Finds the LC_COLLATE record of a locale.
 *
 * NULL stands for the locale the calling thread uses, and LC_GLOBAL_LOCALE
 * for the global locale.  Returns NULL when the locale has no such record.
 */
struct zed_locale_record *
__zed_locale_collate_record(locale_t locale)
{
	struct __locale *selected;

	/* Picks the locale whose record is wanted. */
	if (locale == NULL) {
		selected = effective_locale_category(LC_COLLATE);
	} else if (locale == LC_GLOBAL_LOCALE) {
		locale_initialize();
		selected = __atomic_load_n(&global_category[LC_COLLATE],
					   __ATOMIC_ACQUIRE);
	} else {
		selected = locale;
	}

	/* Succeeded: the collation record of the locale. */
	return selected->categories[LC_COLLATE];
}

size_t
__libc_mb_cur_max(void)
{
	return zed_locale_record_utf8(effective_locale()->categories[LC_CTYPE])
		   ? 4U
		   : 1U;
}

static char
locale_numeric_byte(const char *text)
{
	char *end;
	long value;

	if (text == NULL || *text == '\0')
		return CHAR_MAX;
	errno = 0;
	value = strtol(text, &end, 10);
	return errno == 0 && *end == '\0' && value >= 0 && value <= CHAR_MAX
		   ? (char)value
		   : CHAR_MAX;
}

struct lconv *
localeconv(void)
{
	static struct lconv value;
	struct zed_locale_record *numeric =
	    effective_locale_category(LC_NUMERIC)->categories[LC_NUMERIC];
	struct zed_locale_record *monetary =
	    effective_locale_category(LC_MONETARY)->categories[LC_MONETARY];

#define LOCALE_VALUE(record, key)                                              \
	((char *)zed_locale_record_value((record), KERN_LOCALE_KEY_##key))
	value.decimal_point = LOCALE_VALUE(numeric, DECIMAL_POINT);
	value.thousands_sep = LOCALE_VALUE(numeric, THOUSANDS_SEP);
	value.grouping = LOCALE_VALUE(numeric, GROUPING);
	value.int_curr_symbol = LOCALE_VALUE(monetary, INT_CURR_SYMBOL);
	value.currency_symbol = LOCALE_VALUE(monetary, CURRENCY_SYMBOL);
	value.mon_decimal_point = LOCALE_VALUE(monetary, MON_DECIMAL_POINT);
	value.mon_thousands_sep = LOCALE_VALUE(monetary, MON_THOUSANDS_SEP);
	value.mon_grouping = LOCALE_VALUE(monetary, MON_GROUPING);
	value.positive_sign = LOCALE_VALUE(monetary, POSITIVE_SIGN);
	value.negative_sign = LOCALE_VALUE(monetary, NEGATIVE_SIGN);
	value.int_frac_digits =
	    locale_numeric_byte(LOCALE_VALUE(monetary, INT_FRAC_DIGITS));
	value.frac_digits =
	    locale_numeric_byte(LOCALE_VALUE(monetary, FRAC_DIGITS));
	value.p_cs_precedes =
	    locale_numeric_byte(LOCALE_VALUE(monetary, P_CS_PRECEDES));
	value.p_sep_by_space =
	    locale_numeric_byte(LOCALE_VALUE(monetary, P_SEP_BY_SPACE));
	value.n_cs_precedes =
	    locale_numeric_byte(LOCALE_VALUE(monetary, N_CS_PRECEDES));
	value.n_sep_by_space =
	    locale_numeric_byte(LOCALE_VALUE(monetary, N_SEP_BY_SPACE));
	value.p_sign_posn =
	    locale_numeric_byte(LOCALE_VALUE(monetary, P_SIGN_POSN));
	value.n_sign_posn =
	    locale_numeric_byte(LOCALE_VALUE(monetary, N_SIGN_POSN));

	/*
	 * The locale database carries one set of placement answers, so the
	 * international forms repeat the local ones.  A locale that formats
	 * an international amount differently would need its own keys.
	 */
	value.int_p_cs_precedes = value.p_cs_precedes;
	value.int_p_sep_by_space = value.p_sep_by_space;
	value.int_n_cs_precedes = value.n_cs_precedes;
	value.int_n_sep_by_space = value.n_sep_by_space;
	value.int_p_sign_posn = value.p_sign_posn;
	value.int_n_sign_posn = value.n_sign_posn;
#undef LOCALE_VALUE
	return &value;
}

char *
nl_langinfo(nl_item item)
{
	static char empty[] = "";
	int category = zed_locale_key_category((enum kern_locale_key)item);
	struct __locale *locale;

	if (category < 0)
		return empty;
	locale = effective_locale_category(category);
	return (char *)zed_locale_record_value(locale->categories[category],
					       (enum kern_locale_key)item);
}

/*
 * Compares two strings in the collating sequence of a locale.
 *
 * A locale with collation tables orders by them.  Any other locale, and a
 * comparison whose working memory cannot be had, orders by byte value, which
 * is the order of the code points.
 */
static int
locale_strcoll(locale_t locale, const char *a, const char *b)
{
	int result;
	int ordered;

	/* Orders by the tables of the locale when it has them. */
	ordered = __zed_collate_strcoll(locale, a, b, &result);
	if (ordered)
		return result;

	/* The C locale orders by byte value. */
	return strcmp(a, b);
}

/*
 * Transforms a string so that the byte order of the results is the collating
 * order of the strings.
 *
 * A locale without tables, and a transformation whose working memory cannot
 * be had, leave the string as it is.
 */
static size_t
locale_strxfrm(char *destination, const char *source, size_t count,
	       locale_t locale)
{
	size_t length;
	size_t copied;
	int transformed;

	/* Transforms by the tables of the locale when it has them. */
	transformed =
	    __zed_collate_strxfrm(locale, destination, source, count, &length);
	if (transformed)
		return length;

	/* The C locale copies the string. */
	length = strlen(source);
	if (destination != NULL && count != 0) {
		copied = length < count - 1U ? length : count - 1U;
		memcpy(destination, source, copied);
		destination[copied] = '\0';
	}
	return length;
}

int
strcoll(const char *a, const char *b)
{
	return locale_strcoll(NULL, a, b);
}

size_t
strxfrm(char *destination, const char *source, size_t count)
{
	return locale_strxfrm(destination, source, count, NULL);
}

static mbstate_t *
internal_state(unsigned which)
{
	void *state =
	    __pthread_mbstate != NULL ? __pthread_mbstate(which) : NULL;
	return state != NULL ? (mbstate_t *)state : &bootstrap_states[which];
}

void *
__libc_internal_mbstate(unsigned which)
{
	return which < 4U ? internal_state(which) : NULL;
}

int
mbsinit(const mbstate_t *state)
{
	return state == NULL || state->needed == 0;
}

/*
 * Convert the next multibyte character to a wide character.
 *
 * POSIX.1-2024 XBD 6.2 makes the POSIX locale a set of 256 single-byte
 * characters, so every byte is a valid character there.  zedBSD maps the
 * byte value b to the wide character value b; the value is implementation
 * defined as long as 0 to 0x7f stay the same as ASCII.  See also XSH mbrtowc.
 */
size_t
mbrtowc(wchar_t *result, const char *bytes, size_t count, mbstate_t *state)
{
	mbstate_t *s = state != NULL ? state : internal_state(0);
	size_t used = 0;
	uint32_t value;
	unsigned total;

	if (bytes == NULL) {
		memset(s, 0, sizeof(*s));
		return 0;
	}

	/*
	 * An ASCII character needs no look at the locale: every character set
	 * of the library has them as single bytes at the start of a character.
	 */
	if (count != 0 && s->needed == 0 && (unsigned char)bytes[0] < 0x80U) {
		if (result != NULL)
			*result = (wchar_t)bytes[0];
		return bytes[0] == 0 ? 0 : 1;
	}
	if (!zed_locale_record_utf8(effective_locale()->categories[LC_CTYPE])) {
		unsigned char byte;
		memset(s, 0, sizeof(*s));
		if (count == 0)
			return (size_t)-2;
		byte = (unsigned char)bytes[0];
		if (result != NULL)
			*result = (wchar_t)byte;
		return byte == 0 ? 0 : 1;
	}
	if (s->needed == 0) {
		unsigned char first;
		if (count == 0)
			return (size_t)-2;
		first = (unsigned char)bytes[used++];
		if (first < 0x80U) {
			if (result != NULL)
				*result = (wchar_t)first;
			return first == 0 ? 0 : 1;
		}
		if (first >= 0xc2U && first <= 0xdfU) {
			s->needed = 2;
			s->value = first & 0x1fU;
		} else if (first >= 0xe0U && first <= 0xefU) {
			s->needed = 3;
			s->value = first & 0x0fU;
		} else if (first >= 0xf0U && first <= 0xf4U) {
			s->needed = 4;
			s->value = first & 0x07U;
		} else {
			memset(s, 0, sizeof(*s));
			errno = EILSEQ;
			return (size_t)-1;
		}
		s->seen = 1;
	}
	total = s->needed;
	while (s->seen < s->needed && used < count) {
		unsigned char byte = (unsigned char)bytes[used];
		if ((byte & 0xc0U) != 0x80U) {
			memset(s, 0, sizeof(*s));
			errno = EILSEQ;
			return (size_t)-1;
		}
		s->value = (s->value << 6) | (byte & 0x3fU);
		s->seen++;
		used++;
	}
	if (s->seen != s->needed)
		return (size_t)-2;
	value = s->value;
	if ((total == 2 && value < 0x80U) || (total == 3 && value < 0x800U) ||
	    (total == 4 && value < 0x10000U) || value > 0x10ffffU ||
	    (value >= 0xd800U && value <= 0xdfffU)) {
		memset(s, 0, sizeof(*s));
		errno = EILSEQ;
		return (size_t)-1;
	}
	memset(s, 0, sizeof(*s));
	if (result != NULL)
		*result = (wchar_t)value;
	return used;
}

size_t
mbrlen(const char *s, size_t n, mbstate_t *st)
{
	return mbrtowc(NULL, s, n, st);
}

/*
 * Convert one wide character to its multibyte form.
 *
 * POSIX.1-2024 XBD 6.2 and XSH wcrtomb: in the POSIX locale every wide
 * character value from 0 to 0xff is the single byte of that value (see
 * mbrtowc for the mapping), and a larger value is not a character.
 */
size_t
wcrtomb(char *bytes, wchar_t character, mbstate_t *state)
{
	mbstate_t *s = state != NULL ? state : internal_state(1);
	uint32_t value = (uint32_t)character;
	int utf8;

	/* Converting a character always leaves the state initial. */
	memset(s, 0, sizeof(*s));
	if (bytes == NULL)
		return 1;

	/* Which encoding the locale of the calling thread uses. */
	utf8 = zed_locale_record_utf8(effective_locale()->categories[LC_CTYPE]);

	/* A single-byte locale: the value is the byte itself. */
	if (!utf8) {
		if (value > 0xffU) {
			errno = EILSEQ;
			return (size_t)-1;
		}

		/* The byte is the value. */
		bytes[0] = (char)value;
		return 1;
	}

	/* UTF-8 has no code above 0x10ffff and none for a surrogate. */
	if (value > 0x10ffffU || (value >= 0xd800U && value <= 0xdfffU)) {
		errno = EILSEQ;
		return (size_t)-1;
	}

	/* One byte: ASCII. */
	if (value < 0x80U) {
		bytes[0] = (char)value;
		return 1;
	}

	/* Two bytes. */
	if (value < 0x800U) {
		bytes[0] = (char)(0xc0U | (value >> 6));
		bytes[1] = (char)(0x80U | (value & 0x3fU));
		return 2;
	}

	/* Three bytes. */
	if (value < 0x10000U) {
		bytes[0] = (char)(0xe0U | (value >> 12));
		bytes[1] = (char)(0x80U | ((value >> 6) & 0x3fU));
		bytes[2] = (char)(0x80U | (value & 0x3fU));
		return 3;
	}

	/* Four bytes. */
	bytes[0] = (char)(0xf0U | (value >> 18));
	bytes[1] = (char)(0x80U | ((value >> 12) & 0x3fU));
	bytes[2] = (char)(0x80U | ((value >> 6) & 0x3fU));
	bytes[3] = (char)(0x80U | (value & 0x3fU));
	return 4;
}

/*
 * Convert one byte to a wide character.
 *
 * POSIX.1-2024 XBD 6.2 and XSH btowc: the POSIX locale has 256 single-byte
 * characters, and the wide character value is the byte value (see mbrtowc).
 * A UTF-8 locale only has ASCII as single-byte characters.
 */
wint_t
btowc(int byte)
{
	int utf8;

	/* EOF and any value that is not a byte are not characters. */
	if (byte == EOF || byte < 0 || byte > 0xff)
		return WEOF;

	/* A UTF-8 locale has only ASCII as single-byte characters. */
	utf8 = zed_locale_record_utf8(effective_locale()->categories[LC_CTYPE]);
	if (utf8 && byte > 0x7f)
		return WEOF;

	/* The wide character has the value of the byte. */
	return (wint_t)byte;
}

/*
 * Convert a wide character to the single byte of the same character.
 *
 * POSIX.1-2024 XBD 6.2 and XSH wctob: in the POSIX locale the values 0 to
 * 0xff are single-byte characters (see mbrtowc); a UTF-8 locale only has
 * ASCII as single-byte characters.  Anything else, WEOF included, gives EOF.
 */
int
wctob(wint_t value)
{
	int utf8;
	wint_t limit;

	/* The largest value that is a single-byte character here. */
	utf8 = zed_locale_record_utf8(effective_locale()->categories[LC_CTYPE]);
	limit = 0xffU;
	if (utf8)
		limit = 0x7fU;

	/* A single-byte character has the value of its byte. */
	if (value <= limit)
		return (int)value;

	/* Anything larger, WEOF included, is not a single-byte character. */
	return EOF;
}

size_t
mbsrtowcs(wchar_t *destination, const char **source, size_t count,
	  mbstate_t *state)
{
	const char *input;
	size_t output = 0;
	mbstate_t local;
	if (source == NULL || *source == NULL) {
		errno = EINVAL;
		return (size_t)-1;
	}
	input = *source;
	if (state == NULL) {
		memset(&local, 0, sizeof(local));
		state = &local;
	}
	for (;;) {
		wchar_t value;
		size_t available = strlen(input) + 1U;
		size_t used = mbrtowc(&value, input, available, state);
		if (used == (size_t)-1 || used == (size_t)-2) {
			*source = input;
			return (size_t)-1;
		}
		if (value == 0) {
			if (destination != NULL && output < count)
				destination[output] = 0;
			*source = NULL;
			return output;
		}
		if (destination != NULL) {
			if (output == count) {
				*source = input;
				return output;
			}
			destination[output] = value;
		}
		output++;
		input += used;
	}
}

size_t
wcsrtombs(char *destination, const wchar_t **source, size_t count,
	  mbstate_t *state)
{
	const wchar_t *input;
	size_t output = 0;
	char encoded[4];
	mbstate_t local;
	if (source == NULL || *source == NULL) {
		errno = EINVAL;
		return (size_t)-1;
	}
	input = *source;
	if (state == NULL) {
		memset(&local, 0, sizeof(local));
		state = &local;
	}
	while (*input != 0) {
		size_t bytes = wcrtomb(encoded, *input, state);
		if (bytes == (size_t)-1) {
			*source = input;
			return (size_t)-1;
		}
		if (destination != NULL) {
			if (bytes > count - output) {
				*source = input;
				return output;
			}
			memcpy(destination + output, encoded, bytes);
		}
		output += bytes;
		input++;
	}
	if (destination != NULL && output < count)
		destination[output] = '\0';
	*source = NULL;
	return output;
}

/*
 * The locale-aware forms POSIX.1-2008 added.
 *
 * Each takes the locale to work in rather than reading the thread's current
 * one, and orders or transforms by the collation tables of that locale.
 */

int
strcoll_l(const char *a, const char *b, locale_t locale)
{
	/* Returns the computed result. */
	return locale_strcoll(locale, a, b);
}

size_t
strxfrm_l(char *destination, const char *source, size_t count,
	  locale_t locale)
{
	/* Returns the computed result. */
	return locale_strxfrm(destination, source, count, locale);
}

int
wcscoll_l(const wchar_t *a, const wchar_t *b, locale_t locale)
{
	int result;
	int ordered;

	/* Orders by the tables of the locale when it has them. */
	ordered = __zed_collate_wcscoll(locale, a, b, &result);
	if (ordered)
		return result;

	/* The C locale orders by value. */
	return wcscmp(a, b);
}

size_t
wcsxfrm_l(wchar_t *destination, const wchar_t *source, size_t count,
	  locale_t locale)
{
	size_t length;
	size_t copied;
	int transformed;

	/* Transforms by the tables of the locale when it has them. */
	transformed =
	    __zed_collate_wcsxfrm(locale, destination, source, count, &length);
	if (transformed)
		return length;

	/* The C locale copies the string. */
	length = wcslen(source);
	if (destination != NULL && count != 0) {
		copied = length < count - 1U ? length : count - 1U;
		wmemcpy(destination, source, copied);
		destination[copied] = 0;
	}
	return length;
}

int
toupper_l(int character, locale_t locale)
{
	/* Answers from the tables of the locale, or from the fixed rules. */
	return __zed_byte_map(locale, character, 1);
}

int
tolower_l(int character, locale_t locale)
{
	/* Answers from the tables of the locale, or from the fixed rules. */
	return __zed_byte_map(locale, character, 0);
}

int
iswalpha_l(wint_t character, locale_t locale)
{
	/* Answers from the tables of the locale, or from the fixed rules. */
	return __zed_wide_class(locale, character, ZED_CTYPE_ALPHA);
}

int
iswblank_l(wint_t character, locale_t locale)
{
	/* Answers from the tables of the locale, or from the fixed rules. */
	return __zed_wide_class(locale, character, ZED_CTYPE_BLANK);
}

int
iswcntrl_l(wint_t character, locale_t locale)
{
	/* Answers from the tables of the locale, or from the fixed rules. */
	return __zed_wide_class(locale, character, ZED_CTYPE_CNTRL);
}

int
iswdigit_l(wint_t character, locale_t locale)
{
	/* Answers from the tables of the locale, or from the fixed rules. */
	return __zed_wide_class(locale, character, ZED_CTYPE_DIGIT);
}

int
iswgraph_l(wint_t character, locale_t locale)
{
	/* Answers from the tables of the locale, or from the fixed rules. */
	return __zed_wide_class(locale, character, ZED_CTYPE_GRAPH);
}

int
iswlower_l(wint_t character, locale_t locale)
{
	/* Answers from the tables of the locale, or from the fixed rules. */
	return __zed_wide_class(locale, character, ZED_CTYPE_LOWER);
}

int
iswprint_l(wint_t character, locale_t locale)
{
	/* Answers from the tables of the locale, or from the fixed rules. */
	return __zed_wide_class(locale, character, ZED_CTYPE_PRINT);
}

int
iswpunct_l(wint_t character, locale_t locale)
{
	/* Answers from the tables of the locale, or from the fixed rules. */
	return __zed_wide_class(locale, character, ZED_CTYPE_PUNCT);
}

int
iswspace_l(wint_t character, locale_t locale)
{
	/* Answers from the tables of the locale, or from the fixed rules. */
	return __zed_wide_class(locale, character, ZED_CTYPE_SPACE);
}

int
iswupper_l(wint_t character, locale_t locale)
{
	/* Answers from the tables of the locale, or from the fixed rules. */
	return __zed_wide_class(locale, character, ZED_CTYPE_UPPER);
}

int
iswxdigit_l(wint_t character, locale_t locale)
{
	/* Answers from the tables of the locale, or from the fixed rules. */
	return __zed_wide_class(locale, character, ZED_CTYPE_XDIGIT);
}

int
iswctype_l(wint_t character, wctype_t type, locale_t locale)
{
	/* Answers from the class of the locale the value names. */
	return __zed_wide_iswctype(locale, character, type);
}

wint_t
towupper_l(wint_t character, locale_t locale)
{
	/* Answers from the tables of the locale, or from the fixed rules. */
	return __zed_wide_map(locale, character, 1);
}

wint_t
towlower_l(wint_t character, locale_t locale)
{
	/* Answers from the tables of the locale, or from the fixed rules. */
	return __zed_wide_map(locale, character, 0);
}

wctype_t
wctype_l(const char *name, locale_t locale)
{
	/* Finds the class in the locale, which may define classes of its own. */
	return __zed_wide_wctype(locale, name);
}

/*
 * The bounded conversions POSIX.1-2008 added.
 *
 * They differ from mbsrtowcs and wcsrtombs by also limiting how much of the
 * source may be read, which lets a caller convert a run that is not
 * terminated.  Conversion stops at the terminator, at the output limit, or at
 * the source limit, whichever comes first.
 */

size_t
mbsnrtowcs(wchar_t *destination, const char **source, size_t source_count,
	   size_t count, mbstate_t *state)
{
	const char *input;
	size_t output;
	size_t remaining;
	mbstate_t local;

	/* Rejects a missing source. */
	if (source == NULL || *source == NULL) {
		errno = EINVAL;
		return (size_t)-1;
	}
	input = *source;
	output = 0;
	remaining = source_count;

	/* Uses a private conversion state when the caller kept none. */
	if (state == NULL) {
		memset(&local, 0, sizeof(local));
		state = &local;
	}

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		wchar_t value;
		size_t used;

		/* Stops when the source run is exhausted. */
		if (remaining == 0) {
			*source = input;
			return output;
		}

		/* Stops when the caller's buffer is full. */
		if (destination != NULL && output == count) {
			*source = input;
			return output;
		}
		used = mbrtowc(&value, input, remaining, state);

		/* Reports an unconvertible or incomplete sequence. */
		if (used == (size_t)-1 || used == (size_t)-2) {
			*source = input;
			if (used == (size_t)-2)
				return output;
			errno = EILSEQ;
			return (size_t)-1;
		}

		/* A terminator ends the string and clears the source. */
		if (value == 0) {
			if (destination != NULL && output < count)
				destination[output] = 0;
			*source = NULL;
			return output;
		}
		if (destination != NULL)
			destination[output] = value;
		output++;
		input += used;
		remaining -= used;
	}
}

size_t
wcsnrtombs(char *destination, const wchar_t **source, size_t source_count,
	   size_t count, mbstate_t *state)
{
	const wchar_t *input;
	size_t output;
	size_t remaining;
	mbstate_t local;
	char buffer[MB_LEN_MAX];

	/* Rejects a missing source. */
	if (source == NULL || *source == NULL) {
		errno = EINVAL;
		return (size_t)-1;
	}
	input = *source;
	output = 0;
	remaining = source_count;

	/* Uses a private conversion state when the caller kept none. */
	if (state == NULL) {
		memset(&local, 0, sizeof(local));
		state = &local;
	}

	/* Continue until the operation reaches a terminal state. */
	for (;;) {
		size_t used;

		/* Stops when the source run is exhausted. */
		if (remaining == 0) {
			*source = input;
			return output;
		}
		used = wcrtomb(buffer, *input, state);

		/* Reports an unconvertible character. */
		if (used == (size_t)-1) {
			*source = input;
			errno = EILSEQ;
			return (size_t)-1;
		}

		/* A terminator ends the string and clears the source. */
		if (*input == 0) {
			if (destination != NULL && output < count)
				destination[output] = '\0';
			*source = NULL;
			return output;
		}

		/* Stops when the character would not fit whole. */
		if (destination != NULL && output + used > count) {
			*source = input;
			return output;
		}
		if (destination != NULL)
			memcpy(destination + output, buffer, used);
		output += used;
		input++;
		remaining--;
	}
}

/*
 * Implements the nl langinfo l operation.
 *
 * The locale-aware form POSIX.1-2008 added: the item is read from the named
 * locale rather than from the thread's current one.
 */
char *
nl_langinfo_l(nl_item item, locale_t locale)
{
	locale_t previous;
	char *function_result;

	/* A caller may name the global locale, which is already in effect. */
	if (locale == LC_GLOBAL_LOCALE || locale == NULL)
		return nl_langinfo(item);

	/* Reads the item with the named locale in effect, then restores. */
	previous = uselocale(locale);
	function_result = nl_langinfo(item);
	(void)uselocale(previous);

	/* Returns the computed result. */
	return function_result;
}

/*
 * The remaining locale-aware forms.
 *
 * These are the BSD forms that POSIX does not have.  Each ignores its locale
 * argument and delegates to its locale-free counterpart, so the multibyte
 * and wide-character conversions follow the LC_CTYPE in effect for the
 * calling thread and not the named locale's.  The number and printf forms
 * do not depend on a locale at all.  The variadic ones take the argument
 * list and hand it to the v- form.
 */

struct lconv *
localeconv_l(locale_t locale)
{
	(void)locale;

	/* Returns the computed result. */
	return localeconv();
}

float
strtof_l(const char *text, char **end, locale_t locale)
{
	(void)locale;

	/* Returns the computed result. */
	return strtof(text, end);
}

double
strtod_l(const char *text, char **end, locale_t locale)
{
	(void)locale;

	/* Returns the computed result. */
	return strtod(text, end);
}

long double
strtold_l(const char *text, char **end, locale_t locale)
{
	(void)locale;

	/* Returns the computed result. */
	return strtold(text, end);
}

int
btowc_l(int character, locale_t locale)
{
	(void)locale;

	/* Returns the computed result. */
	return (int)btowc(character);
}

int
wctob_l(wint_t character, locale_t locale)
{
	(void)locale;

	/* Returns the computed result. */
	return wctob(character);
}

size_t
mbrlen_l(const char *text, size_t count, mbstate_t *state, locale_t locale)
{
	(void)locale;

	/* Returns the computed result. */
	return mbrlen(text, count, state);
}

size_t
mbrtowc_l(wchar_t *result, const char *text, size_t count, mbstate_t *state,
	  locale_t locale)
{
	(void)locale;

	/* Returns the computed result. */
	return mbrtowc(result, text, count, state);
}

int
mbtowc_l(wchar_t *result, const char *text, size_t count, locale_t locale)
{
	(void)locale;

	/* Returns the computed result. */
	return mbtowc(result, text, count);
}

size_t
mbsrtowcs_l(wchar_t *destination, const char **source, size_t count,
	    mbstate_t *state, locale_t locale)
{
	(void)locale;

	/* Returns the computed result. */
	return mbsrtowcs(destination, source, count, state);
}

size_t
mbsnrtowcs_l(wchar_t *destination, const char **source, size_t source_count,
	     size_t count, mbstate_t *state, locale_t locale)
{
	(void)locale;

	/* Returns the computed result. */
	return mbsnrtowcs(destination, source, source_count, count, state);
}

size_t
wcrtomb_l(char *destination, wchar_t character, mbstate_t *state,
	  locale_t locale)
{
	(void)locale;

	/* Returns the computed result. */
	return wcrtomb(destination, character, state);
}

size_t
wcsnrtombs_l(char *destination, const wchar_t **source, size_t source_count,
	     size_t count, mbstate_t *state, locale_t locale)
{
	(void)locale;

	/* Returns the computed result. */
	return wcsnrtombs(destination, source, source_count, count, state);
}

int
snprintf_l(char *buffer, size_t size, locale_t locale, const char *format, ...)
{
	va_list arguments;
	int function_result;

	/* The locale changes nothing here. */
	(void)locale;
	va_start(arguments, format);
	function_result = vsnprintf(buffer, size, format, arguments);
	va_end(arguments);

	/* Returns the computed result. */
	return function_result;
}

int
asprintf_l(char **result, locale_t locale, const char *format, ...)
{
	va_list arguments;
	int function_result;

	/* The locale changes nothing here. */
	(void)locale;
	va_start(arguments, format);
	function_result = vasprintf(result, format, arguments);
	va_end(arguments);

	/* Returns the computed result. */
	return function_result;
}

/*
 * The byte classifications in a locale (POSIX).
 *
 * This C library classifies single bytes the same way in every locale (the
 * locales differ in their messages and their multibyte encoding), so each
 * asks the classification of the current locale.
 */
int
isalnum_l(
	int character,
	locale_t locale)
{
	int answer;

	/* Answers from the tables of the locale, or from the fixed rules. */
	answer = __zed_byte_class(locale, character, ZED_CTYPE_ALPHA | ZED_CTYPE_DIGIT);

	/* Succeeded: whether the byte is of the class. */
	return answer;
}

/* Tells whether a byte is of the class isalpha() names, in a locale. */
int
isalpha_l(
	int character,
	locale_t locale)
{
	int answer;

	/* Answers from the tables of the locale, or from the fixed rules. */
	answer = __zed_byte_class(locale, character, ZED_CTYPE_ALPHA);

	/* Succeeded: whether the byte is of the class. */
	return answer;
}

/* Tells whether a byte is of the class isblank() names, in a locale. */
int
isblank_l(
	int character,
	locale_t locale)
{
	int answer;

	/* Answers from the tables of the locale, or from the fixed rules. */
	answer = __zed_byte_class(locale, character, ZED_CTYPE_BLANK);

	/* Succeeded: whether the byte is of the class. */
	return answer;
}

/* Tells whether a byte is of the class iscntrl() names, in a locale. */
int
iscntrl_l(
	int character,
	locale_t locale)
{
	int answer;

	/* Answers from the tables of the locale, or from the fixed rules. */
	answer = __zed_byte_class(locale, character, ZED_CTYPE_CNTRL);

	/* Succeeded: whether the byte is of the class. */
	return answer;
}

/* Tells whether a byte is of the class isdigit() names, in a locale. */
int
isdigit_l(
	int character,
	locale_t locale)
{
	int answer;

	/* Answers from the tables of the locale, or from the fixed rules. */
	answer = __zed_byte_class(locale, character, ZED_CTYPE_DIGIT);

	/* Succeeded: whether the byte is of the class. */
	return answer;
}

/* Tells whether a byte is of the class isgraph() names, in a locale. */
int
isgraph_l(
	int character,
	locale_t locale)
{
	int answer;

	/* Answers from the tables of the locale, or from the fixed rules. */
	answer = __zed_byte_class(locale, character, ZED_CTYPE_GRAPH);

	/* Succeeded: whether the byte is of the class. */
	return answer;
}

/* Tells whether a byte is of the class islower() names, in a locale. */
int
islower_l(
	int character,
	locale_t locale)
{
	int answer;

	/* Answers from the tables of the locale, or from the fixed rules. */
	answer = __zed_byte_class(locale, character, ZED_CTYPE_LOWER);

	/* Succeeded: whether the byte is of the class. */
	return answer;
}

/* Tells whether a byte is of the class isprint() names, in a locale. */
int
isprint_l(
	int character,
	locale_t locale)
{
	int answer;

	/* Answers from the tables of the locale, or from the fixed rules. */
	answer = __zed_byte_class(locale, character, ZED_CTYPE_PRINT);

	/* Succeeded: whether the byte is of the class. */
	return answer;
}

/* Tells whether a byte is of the class ispunct() names, in a locale. */
int
ispunct_l(
	int character,
	locale_t locale)
{
	int answer;

	/* Answers from the tables of the locale, or from the fixed rules. */
	answer = __zed_byte_class(locale, character, ZED_CTYPE_PUNCT);

	/* Succeeded: whether the byte is of the class. */
	return answer;
}

/* Tells whether a byte is of the class isspace() names, in a locale. */
int
isspace_l(
	int character,
	locale_t locale)
{
	int answer;

	/* Answers from the tables of the locale, or from the fixed rules. */
	answer = __zed_byte_class(locale, character, ZED_CTYPE_SPACE);

	/* Succeeded: whether the byte is of the class. */
	return answer;
}

/* Tells whether a byte is of the class isupper() names, in a locale. */
int
isupper_l(
	int character,
	locale_t locale)
{
	int answer;

	/* Answers from the tables of the locale, or from the fixed rules. */
	answer = __zed_byte_class(locale, character, ZED_CTYPE_UPPER);

	/* Succeeded: whether the byte is of the class. */
	return answer;
}

/* Tells whether a byte is of the class isxdigit() names, in a locale. */
int
isxdigit_l(
	int character,
	locale_t locale)
{
	int answer;

	/* Answers from the tables of the locale, or from the fixed rules. */
	answer = __zed_byte_class(locale, character, ZED_CTYPE_XDIGIT);

	/* Succeeded: whether the byte is of the class. */
	return answer;
}

/* Tells whether a wide character is a letter or a digit, in a locale. */
int
iswalnum_l(
	wint_t character,
	locale_t locale)
{
	int answer;

	/* Answers from the tables of the locale, or from the fixed rules. */
	answer = __zed_wide_class(locale, character,
				  ZED_CTYPE_ALPHA | ZED_CTYPE_DIGIT);

	/* Succeeded: whether the character is a letter or a digit. */
	return answer;
}

/* Finds a character mapping by its name (tolower, toupper), in a locale. */
wctrans_t
wctrans_l(
	const char *name,
	locale_t locale)
{
	wctrans_t mapping;

	/* The locale changes nothing here. */
	(void)locale;

	/* The mappings are the same in every locale. */
	mapping = wctrans(name);

	/* Succeeded: the mapping, or 0 for a name there is none of. */
	return mapping;
}

/* Maps a wide character with a mapping wctrans_l found, in a locale. */
wint_t
towctrans_l(
	wint_t character,
	wctrans_t mapping,
	locale_t locale)
{
	wint_t mapped;

	/* Maps with the tables of the locale, or by the fixed rules. */
	mapped = character;
	if (mapping == 1)
		mapped = __zed_wide_map(locale, character, 0);
	else if (mapping == 2)
		mapped = __zed_wide_map(locale, character, 1);

	/* Succeeded: the mapped character. */
	return mapped;
}

void __locale_fork_lock(void);
void __locale_fork_unlock(void);

/*
 * Acquires the locale table spin lock before fork().
 */
void
__locale_fork_lock(
	void)
{
	/* Holds locale_lock_word across fork() so the child sees consistent tables. */
	locale_lock();
}

/*
 * Releases the locale table spin lock after fork().
 */
void
__locale_fork_unlock(
	void)
{
	/* Gives locale_lock_word back in both parent and child. */
	locale_unlock();
}
