/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Runs a script as browser --js does, with one function more that says how
 * much room a FinalizationRegistry has for its records.
 *
 *   test SCRIPT
 *
 * No script can see that room, and nothing of the library tells it.  So the
 * registry's source is a part of this program, which is linked without the
 * library's own object of it, and which adds the function where the realm gets
 * its FinalizationRegistry.
 */

/* The installer of the source below goes by another name here, for the one of this file calls it. */
#define js_builtin_install_weakref registry_room_install_own
#include "js/builtin_weakref.c"
#undef js_builtin_install_weakref

#include "userland/desktop/portable.h"

#include <browser/browser.h>
#include <malloc.h>
#include <stdio.h>

/* What registryroom(registry, what) tells. */
enum registry_room {
	/* The records there are places for. */
	REGISTRY_ROOM_PLACES,
	/* The bytes the allocator has given for the arrays. */
	REGISTRY_ROOM_MEMORY,
	/* The bytes the heap was told of. */
	REGISTRY_ROOM_TOLD
};

int js_builtin_install_weakref(struct vm_realm *realm);

static int registry_room_tell(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/*
 * Runs the script the program is given.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* The script. */
	if (argc != 2) {
		fprintf(stderr, "usage: test SCRIPT\n");
		return 2;
	}

	/* The run, whose collections look at the stack up to this frame. */
	status = browser_script_tool(BROWSER_SCRIPT_RUN, argv[1], 0, PORTABLE_FRAME_ADDRESS());
	return status;
}

/*
 * Installs WeakRef and FinalizationRegistry, and registryroom, for the
 * library's list of the built-ins.
 */
int
js_builtin_install_weakref(
	struct vm_realm *realm)
{
	int error;

	/* What the source has. */
	error = registry_room_install_own(realm);
	if (error != 0)
		return error;

	/* The function of the test. */
	error = js_builtin_method(realm, realm->global, "registryroom", 2, registry_room_tell);
	if (error != 0)
		return error;

	/* Succeeded: the realm has them all. */
	return 0;
}

/* registryroom(registry, what): a number of enum registry_room. */
static int
registry_room_tell(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct weak_registry *registry;
	size_t room;
	int status;

	UNUSED_PARAMETER(this_value);

	/* Only a registry has room. */
	*result = VM_VALUE_UNDEFINED;
	registry = registry_of(js_argument(args, count, 0));
	if (registry == NULL) {
		status = vm_throw_type_error(realm, "registryroom: not a FinalizationRegistry");
		return status;
	}

	/* The one that is asked for. */
	if (js_argument(args, count, 1) == vm_value_int32(REGISTRY_ROOM_PLACES))
		room = registry->capacity;
	else if (js_argument(args, count, 1) == vm_value_int32(REGISTRY_ROOM_MEMORY))
		room = malloc_usable_size(registry->pairs) + malloc_usable_size(registry->held) + malloc_usable_size(registry->links);
	else
		room = registry->tracked_bytes;

	/* Succeeded: the number. */
	*result = vm_value_number((double)room);
	return 0;
}
