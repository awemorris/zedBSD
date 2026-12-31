/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Installing from the repository, updating and upgrading.
 *
 * Each of the three commands works out a plan first and carries it out
 * after.  The plan is a list of steps in the order they are done, each
 * step the installing of one package (a new one, or the new version of
 * an installed one); a package comes after the packages it needs, which
 * the INDEX names.  Making the whole plan before touching anything finds a
 * missing package, a cycle or a made-for-another-ABI package early, and
 * every package file is downloaded and checked against the INDEX before the
 * first one is installed, so a bad file refuses the whole command and
 * leaves the system as it was.  The steps are then installed one by one
 * (install.c); each is complete in itself, so if one fails the earlier ones
 * stay installed and the later ones are not tried.
 *
 * Which packages a plan holds depends on the command:
 *
 *   install NAME...   the named packages that are not installed, and the
 *                     packages they need that are not installed
 *   update NAME       the package, if the INDEX has a newer version, and
 *                     the packages the new version needs that are not
 *                     installed
 *   upgrade           every installed package that the INDEX has a newer
 *                     version of, and what they need; a package an
 *                     installed package needs that has a newer version
 *                     too is updated first
 */

#include "pkg.h"
#include "report.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * One step of a plan: the package to install, whether it replaces the
 * installed version, and where its downloaded file is once it has been
 * fetched.
 */
struct update_step {
	const struct pkg_index_entry *entry;
	int replace;
	char path[PKG_PATH_MAX];
};

/* What the repository has to offer for an installed package. */
enum update_state {
	/* The repository has a newer version. */
	UPDATE_NEWER,

	/* The installed version is the repository's or newer. */
	UPDATE_CURRENT,

	/* The repository does not have the package at all. */
	UPDATE_ABSENT,

	/* The installed package's record cannot be read. */
	UPDATE_DAMAGED
};

/*
 * A plan under construction: the repository's INDEX, the steps so far in
 * the order to do them, the chain of packages whose needs are being
 * followed (to find a cycle), and whether a needed package that is
 * installed and has a newer version is to be updated as well.
 */
struct update_plan {
	const struct pkg_conf *conf;
	const struct pkg_index *index;
	struct update_step *step;
	size_t count;
	size_t capacity;
	struct pkg_names chain;
	int follow_updates;
};

static enum update_state update_available(const struct update_plan *plan, const char *name, const struct pkg_index_entry **entry, char *installed_version, size_t capacity);
static int update_visit(struct update_plan *plan, const char *name, int top);
static int update_base_abi_too_new(const struct pkg_conf *conf, const struct pkg_index_entry *entry, unsigned *system_version);
static int update_add_step(struct update_plan *plan, const struct pkg_index_entry *entry, int replace);
static int update_planned(const struct update_plan *plan, const char *name);
static void update_chain_text(const struct update_plan *plan, const char *name, char *text, size_t capacity);
static int update_run(struct update_plan *plan);
static void update_tell_plan(const struct update_plan *plan);
static void update_plan_free(struct update_plan *plan);

/*
 * Installs packages by name from the repository, with what they need.
 *
 * A name that is installed already is said to be and passed over.
 * Returns 0 when everything asked for is installed at the end, and an
 * errno value, after saying why, otherwise.
 */
int
repo_install(
	const struct pkg_conf *conf,
	char **names,
	int count)
{
	struct pkg_index index;
	struct update_plan plan;
	struct pkg_meta meta;
	int valid;
	int installed;
	int i;
	int error;

	/* Reads the repository's index. */
	error = repo_load_index(conf, &index);
	if (error != 0)
		return error;

	/* Starts the plan. */
	memset(&plan, 0, sizeof(plan));
	plan.conf = conf;
	plan.index = &index;

	/* Adds each name asked for, with what it needs. */
	for (i = 0; i < count; i++) {
		valid = pkg_name_valid(names[i]);
		if (!valid) {
			pkg_error("'%s' is not a package name", names[i]);
			error = EINVAL;
			goto cleanup;
		}

		/* A package that is installed is not installed again. */
		installed = db_exists(conf, names[i]);
		if (installed) {
			error = db_load_meta(conf, names[i], &meta);
			if (error != 0)
				goto cleanup;
			report_package_present(meta.name, meta.version);
			continue;
		}

		/* Plans the package and what it needs. */
		error = update_visit(&plan, names[i], 1);
		if (error != 0)
			goto cleanup;
	}

	/* Downloads and installs the plan. */
	error = update_run(&plan);

cleanup:
	/* Releases the plan and the index. */
	update_plan_free(&plan);
	meta_index_free(&index);

	/* Reports whether the packages are installed. */
	return error;
}

/*
 * Replaces an installed package with the repository's newer version.
 *
 * A package whose installed version is the repository's or newer is said
 * to be up to date, which is a success.  The packages the new version
 * needs and that are not installed are installed first.
 */
int
update_package(
	const struct pkg_conf *conf,
	const char *name)
{
	struct pkg_index index;
	struct update_plan plan;
	const struct pkg_index_entry *entry;
	char version[PKG_VERSION_MAX];
	enum update_state state;
	int valid;
	int installed;
	int error;

	/* The name has to be one a package can have. */
	valid = pkg_name_valid(name);
	if (!valid) {
		pkg_error("'%s' is not a package name", name);
		return EINVAL;
	}

	/* The package has to be installed. */
	installed = db_exists(conf, name);
	if (!installed) {
		pkg_error("%s is not installed (sysinst install %s)", name, name);
		return ENOENT;
	}

	/* Reads the repository's index. */
	error = repo_load_index(conf, &index);
	if (error != 0)
		return error;

	/* Starts the plan. */
	memset(&plan, 0, sizeof(plan));
	plan.conf = conf;
	plan.index = &index;

	/* Sees whether the repository has a newer version. */
	state = update_available(&plan, name, &entry, version, sizeof(version));
	if (state == UPDATE_DAMAGED) {
		error = EINVAL;
		goto cleanup;
	}
	if (state == UPDATE_ABSENT) {
		pkg_error("%s is not in the repository", name);
		error = ENOENT;
		goto cleanup;
	}
	if (state == UPDATE_CURRENT) {
		report_package_current(name, version);
		error = 0;
		goto cleanup;
	}

	/* Plans the package and what its new version needs, then installs. */
	error = update_visit(&plan, name, 1);
	if (error != 0)
		goto cleanup;
	error = update_run(&plan);

cleanup:
	/* Releases the plan and the index. */
	update_plan_free(&plan);
	meta_index_free(&index);

	/* Reports whether the package is up to date. */
	return error;
}

/*
 * Updates every installed package that the repository has a newer version
 * of.
 *
 * A package the repository does not have (one installed from a file, say)
 * is left alone, and so is one made for another ABI, with a warning.  A
 * package comes after the packages it needs that are updated too.  With
 * dry_run the packages that would be updated are only listed, a line each of
 * the plan; changed is the number of packages updated (or listed).
 */
int
upgrade_all(
	const struct pkg_conf *conf,
	int dry_run,
	unsigned *changed)
{
	struct pkg_index index;
	struct pkg_names names;
	struct update_plan plan;
	const struct pkg_index_entry *entry;
	char version[PKG_VERSION_MAX];
	enum update_state state;
	unsigned system_base_abi;
	size_t i;
	int difference;
	int too_new;
	int noted;
	int error;

	/* Lists the installed packages. */
	*changed = 0;
	noted = 0;
	memset(&names, 0, sizeof(names));
	error = db_list(conf, &names);
	if (error != 0) {
		pkg_names_free(&names);
		return error;
	}

	/* Reads the repository's index. */
	error = repo_load_index(conf, &index);
	if (error != 0) {
		pkg_names_free(&names);
		return error;
	}

	/* Starts the plan, which follows the updates of what a package needs. */
	memset(&plan, 0, sizeof(plan));
	plan.conf = conf;
	plan.index = &index;
	plan.follow_updates = 1;

	/* Plans each installed package that has a newer version. */
	for (i = 0; i < names.count; i++) {
		state = update_available(&plan, names.item[i], &entry, version, sizeof(version));
		if (state != UPDATE_NEWER)
			continue;

		/* A package made for another ABI is not taken, unless -f. */
		difference = strcmp(entry->abi, conf->abi);
		if (difference != 0 && !conf->force) {
			pkg_warning("%s-%s is made for %s, this system is %s; not updated (-f updates it anyway)", entry->name, entry->version, entry->abi, conf->abi);
			continue;
		}

		/* A package built for a newer base than this system's is not taken, unless -f. */
		too_new = update_base_abi_too_new(conf, entry, &system_base_abi);
		if (too_new && !conf->force) {
			pkg_warning("%s-%s needs base ABI %u, this system has %u; not updated (-f updates it anyway)", entry->name, entry->version, entry->base_abi, system_base_abi);
			if (!noted) {
				conf_base_abi_note(conf);
				noted = 1;
			}
			continue;
		}

		error = update_visit(&plan, names.item[i], 1);
		if (error != 0)
			goto cleanup;
	}

	/* Nothing to do is a success. */
	if (plan.count == 0U) {
		report_packages_current();
		error = 0;
		goto cleanup;
	}

	/* Lists the plan, or downloads and installs it. */
	if (dry_run) {
		update_tell_plan(&plan);
		*changed = (unsigned)plan.count;
		error = 0;
		goto cleanup;
	}
	error = update_run(&plan);
	if (error == 0)
		*changed = (unsigned)plan.count;

cleanup:
	/* Releases the plan, the list and the index. */
	update_plan_free(&plan);
	pkg_names_free(&names);
	meta_index_free(&index);

	/* Reports whether the packages are up to date. */
	return error;
}

/*
 * Tells what the repository has to offer for an installed package.
 *
 * The installed version is given in installed_version, and the
 * repository's entry in entry when it has the package.  A record that
 * cannot be read is reported (by the read) and is UPDATE_DAMAGED.
 */
static enum update_state
update_available(
	const struct update_plan *plan,
	const char *name,
	const struct pkg_index_entry **entry,
	char *installed_version,
	size_t capacity)
{
	struct pkg_meta meta;
	size_t length;
	int order;
	int error;

	/* Reads the installed version. */
	error = db_load_meta(plan->conf, name, &meta);
	if (error != 0)
		return UPDATE_DAMAGED;
	length = strlen(meta.version);
	if (length >= capacity)
		return UPDATE_DAMAGED;
	memcpy(installed_version, meta.version, length + 1U);

	/* The repository may not have the package. */
	*entry = meta_index_find(plan->index, name);
	if (*entry == NULL)
		return UPDATE_ABSENT;

	/* The installed version is the repository's or newer. */
	order = version_compare((*entry)->version, meta.version);
	if (order <= 0)
		return UPDATE_CURRENT;

	/* The repository has a newer version. */
	return UPDATE_NEWER;
}

/*
 * Plans one package and, before it, what it needs.
 *
 * top says the package was named by the user (or is an installed package
 * being upgraded) rather than reached as a need.  A package that is
 * installed and is not due for an update is left out; a need that is not
 * installed is planned as a new install; a need that is installed with a
 * newer version in the repository is updated only when the plan follows
 * updates.  The plan holds each package once.
 */
static int
update_visit(
	struct update_plan *plan,
	const char *name,
	int top)
{
	char chain_text[PKG_PATH_MAX];
	char word[PKG_NAME_MAX];
	const struct pkg_index_entry *entry;
	struct pkg_meta meta;
	const char *cursor;
	int installed;
	int replace;
	int order;
	int on_chain;
	unsigned system_base_abi;
	int difference;
	int too_new;
	int planned;
	int more;
	int error;

	/* A package already in the plan is not planned again. */
	planned = update_planned(plan, name);
	if (planned)
		return 0;

	/* The repository has to have the package. */
	entry = meta_index_find(plan->index, name);
	if (entry == NULL) {
		if (top)
			pkg_error("%s is not in the repository", name);
		else
			pkg_error("%s needs a package that is not in the repository", plan->chain.item[plan->chain.count - 1U]);
		return ENOENT;
	}

	/* A package that needs itself, directly or not, cannot be installed first. */
	on_chain = pkg_names_has(&plan->chain, name);
	if (on_chain) {
		update_chain_text(plan, name, chain_text, sizeof(chain_text));
		pkg_error("the packages need each other: %s", chain_text);
		return ELOOP;
	}

	/* An installed package is replaced when the repository's version is newer and an update is wanted. */
	replace = 0;
	installed = db_exists(plan->conf, name);
	if (installed) {
		error = db_load_meta(plan->conf, name, &meta);
		if (error != 0)
			return error;
		order = version_compare(entry->version, meta.version);
		if (order > 0 && (top || plan->follow_updates))
			replace = 1;
		else
			return 0;
	}

	/* A package for another ABI is not installed unless -f. */
	difference = strcmp(entry->abi, plan->conf->abi);
	if (difference != 0 && !plan->conf->force) {
		pkg_error("%s-%s is made for %s, this system is %s (-f installs it anyway)", entry->name, entry->version, entry->abi, plan->conf->abi);
		return EINVAL;
	}

	/* A package built for a newer base than this system's is not installed, before anything is downloaded, unless -f. */
	too_new = update_base_abi_too_new(plan->conf, entry, &system_base_abi);
	if (too_new && !plan->conf->force) {
		pkg_error("%s-%s needs base ABI %u, this system has %u (use -f to install anyway)", entry->name, entry->version, entry->base_abi, system_base_abi);
		conf_base_abi_note(plan->conf);
		return EINVAL;
	}

	/* Plans what the package needs before it. */
	error = pkg_names_add(&plan->chain, name);
	if (error != 0)
		return error;
	cursor = entry->depends;
	for (;;) {
		more = meta_next_depend(&cursor, word, sizeof(word));
		if (more <= 0)
			break;
		error = update_visit(plan, word, 0);
		if (error != 0)
			return error;
	}
	free(plan->chain.item[plan->chain.count - 1U]);
	plan->chain.count--;

	/* Plans the package itself. */
	error = update_add_step(plan, entry, replace);
	if (error != 0)
		return error;

	/* Succeeded: the package and its needs are planned. */
	return 0;
}

/* Appends a step to the plan. */
static int
update_add_step(
	struct update_plan *plan,
	const struct pkg_index_entry *entry,
	int replace)
{
	struct update_step *bigger;
	size_t capacity;

	/* Makes room for one more step. */
	if (plan->count >= plan->capacity) {
		capacity = plan->capacity * 2U;
		if (capacity == 0U)
			capacity = 8U;
		bigger = realloc(plan->step, capacity * sizeof(plan->step[0]));
		if (bigger == NULL) {
			pkg_error("out of memory");
			return ENOMEM;
		}
		plan->step = bigger;
		plan->capacity = capacity;
	}

	/* Fills the step. */
	plan->step[plan->count].entry = entry;
	plan->step[plan->count].replace = replace;
	plan->step[plan->count].path[0] = '\0';
	plan->count++;

	/* Succeeded: the step is in the plan. */
	return 0;
}

/*
 * Tells whether the base ABI version a package needs is newer than the system's.
 *
 * The INDEX line gives the need; a line that gives none needs nothing.  The
 * system's version is stored in system_version when the package needs one.
 */
static int
update_base_abi_too_new(
	const struct pkg_conf *conf,
	const struct pkg_index_entry *entry,
	unsigned *system_version)
{
	/* A package that states no need cannot be too new. */
	if (entry->base_abi == 0U)
		return 0;

	/* Asks what this system (or the root under -r) has. */
	*system_version = conf_base_abi(conf);
	if (entry->base_abi > *system_version)
		return 1;

	/* The system's base is new enough. */
	return 0;
}

/* Tells whether a package is a step of the plan already. */
static int
update_planned(
	const struct update_plan *plan,
	const char *name)
{
	size_t i;
	int difference;

	/* Compares the name with each step's package. */
	for (i = 0; i < plan->count; i++) {
		difference = strcmp(plan->step[i].entry->name, name);
		if (difference == 0)
			return 1;
	}

	/* The plan does not have it. */
	return 0;
}

/* Writes the chain of packages that lead to a name, as "a -> b -> a", for the message about a cycle. */
static void
update_chain_text(
	const struct update_plan *plan,
	const char *name,
	char *text,
	size_t capacity)
{
	size_t used;
	size_t i;
	int written;

	/* Writes each package of the chain, then the one that closes the cycle. */
	text[0] = '\0';
	used = 0;
	for (i = 0; i < plan->chain.count; i++) {
		written = snprintf(text + used, capacity - used, "%s -> ", plan->chain.item[i]);
		if (written < 0 || (size_t)written >= capacity - used)
			return;
		used += (size_t)written;
	}
	written = snprintf(text + used, capacity - used, "%s", name);
	if (written < 0 || (size_t)written >= capacity - used)
		return;
}

/*
 * Carries a plan out.
 *
 * Every package file is downloaded and checked first.  The packages are
 * then installed in the order of the steps, each with +SOURCE set to the
 * repository and a check that the file is the package the INDEX named.
 * The first failure stops the run.
 */
static int
update_run(
	struct update_plan *plan)
{
	struct install_request request;
	char source[PKG_PATH_MAX + 8U];
	char old_version[PKG_VERSION_MAX];
	struct pkg_meta meta;
	const struct pkg_index_entry *entry;
	size_t length;
	size_t i;
	int written;
	int old_known;
	int error;

	/* Nothing to do. */
	if (plan->count == 0U)
		return 0;

	/* Names the source of the packages: the repository, without slashes at its end. */
	length = strlen(plan->conf->repo);
	while (length > 0U && plan->conf->repo[length - 1U] == '/')
		length--;
	written = snprintf(source, sizeof(source), "repo:%.*s", (int)length, plan->conf->repo);
	if (written < 0 || (size_t)written >= sizeof(source)) {
		pkg_error("the repository's URL is too long");
		return ENAMETOOLONG;
	}

	/* A person is shown what will change before anything is fetched; a program is not (these lines are -n's). */
	if (!report_is_machine()) {
		update_tell_plan(plan);
		report_plan_end(0);
	}

	/* Downloads and checks every package file before anything is installed. */
	for (i = 0; i < plan->count; i++) {
		entry = plan->step[i].entry;
		report_package_fetch(entry->name, entry->version);
		error = repo_fetch_package(plan->conf, entry, plan->step[i].path, sizeof(plan->step[i].path));
		if (error != 0)
			return error;
	}

	/* Installs the packages in order. */
	for (i = 0; i < plan->count; i++) {
		entry = plan->step[i].entry;
		memset(&request, 0, sizeof(request));
		request.source = source;
		request.expect_name = entry->name;
		request.expect_version = entry->version;
		request.replace = plan->step[i].replace;

		/* Notes the version a replacement takes the place of, before its record is replaced. */
		old_known = 0;
		if (plan->step[i].replace) {
			error = db_load_meta(plan->conf, entry->name, &meta);
			if (error == 0) {
				memcpy(old_version, meta.version, sizeof(old_version));
				old_known = 1;
			}
		}


		/* Installs the package, replacing the installed one when the step says so. */
		error = install_package_as(plan->conf, plan->step[i].path, &request);
		if (error != 0) {
			if (i + 1U < plan->count)
				pkg_error("stopped at %s-%s: %lu more packages were not installed", entry->name, entry->version, (unsigned long)(plan->count - i - 1U));
			return error;
		}

		/*
		 * A package that replaced an installed one needs neither its
		 * old package file nor its own any longer, so both leave the
		 * cache.  A package installed new keeps its file, as an
		 * install of a package does.
		 */
		if (plan->step[i].replace) {
			if (old_known)
				repo_cache_forget_version(plan->conf, entry->name, old_version);
			repo_cache_forget(plan->conf, entry->file);
		}
	}

	/* Succeeded: every package of the plan is installed. */
	return 0;
}

/* Writes the line of the plan for each step: what will be updated, and what will be installed with it. */
static void
update_tell_plan(
	const struct update_plan *plan)
{
	const struct pkg_index_entry *entry;
	struct pkg_meta meta;
	const char *old;
	size_t i;
	int error;

	/* Each step. */
	for (i = 0; i < plan->count; i++) {
		entry = plan->step[i].entry;

		/* A person is also told the version a replaced package has now. */
		old = NULL;
		if (!report_is_machine() && plan->step[i].replace) {
			old = "unknown";
			error = db_load_meta(plan->conf, entry->name, &meta);
			if (error == 0)
				old = meta.version;
		}
		report_plan_package(entry->name, old, entry->version, entry->size);
	}
}

/* Frees what a plan holds. */
static void
update_plan_free(
	struct update_plan *plan)
{
	/* Frees the steps and the chain. */
	free(plan->step);
	plan->step = NULL;
	plan->count = 0;
	plan->capacity = 0;
	pkg_names_free(&plan->chain);
}
