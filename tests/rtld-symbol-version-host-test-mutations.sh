#!/bin/sh
# Mutation check of tests/rtld-symbol-version-host-test.sh,
# tests/rtld-startup-host-test.sh and tests/rtld-unload-host-test.sh.
#
#   sh tests/rtld-symbol-version-host-test-mutations.sh [WORKDIR]
#
# Each mutation changes one thing in a copy of src/rtld/rtld.c; one of the
# tests must FAIL for it.  The unload test is first run with the loader
# unchanged, and only a check that does not fail then counts.  Prints
# `Mn: KILLED` or `Mn: SURVIVED` and a last line with the count; exits 1 if any
# mutation survived, did not apply or did not build.
# WORKDIR must not hold an earlier run; nothing is removed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/rtld-symbol-version-mut.XXXXXX")}
mkdir -p "$WORK"
WORK=$(cd "$WORK" && pwd)
echo "work directory: $WORK"
survived=0
n=0

# unload_failures LOG: the names of the checks that failed in a log, sorted.
unload_failures() {
	sed -n 's/^FAIL: \([^:]*\):.*/\1/p' "$1" | LC_ALL=C sort
}

# The unload test of the loader unchanged.
TREE=$ROOT timeout 300 sh "$ROOT/tests/rtld-unload-host-test.sh" "$WORK/baseline" >"$WORK/baseline.log" 2>&1
grep -q ' checks, ' "$WORK/baseline.log" || {
	echo "the unload test did not run: $WORK/baseline.log"
	exit 1
}
unload_failures "$WORK/baseline.log" >"$WORK/baseline.failures"

# mutate ID PERL-EXPRESSION: applies the expression to a copy of the loader's
# source, then runs the three tests on that copy.
mutate() {
	id=$1
	expr=$2
	n=$((n + 1))
	dir=$WORK/$id
	mkdir -p "$dir/src"
	cp -R "$ROOT/src/rtld" "$dir/src/"
	cp -R "$ROOT/include" "$dir/"
	perl -0pi -e "$expr" "$dir/src/rtld/rtld.c"
	if cmp -s "$ROOT/src/rtld/rtld.c" "$dir/src/rtld/rtld.c"; then
		echo "$id: NOT APPLIED"
		survived=$((survived + 1))
		return
	fi
	TREE=$dir timeout 300 sh "$ROOT/tests/rtld-symbol-version-host-test.sh" "$dir/work" >"$dir/run.log" 2>&1
	first=$?
	TREE=$dir timeout 300 sh "$ROOT/tests/rtld-startup-host-test.sh" "$dir/startup" >>"$dir/run.log" 2>&1
	second=$?
	TREE=$dir timeout 300 sh "$ROOT/tests/rtld-unload-host-test.sh" "$dir/unload" >"$dir/unload.log" 2>&1
	unload_failures "$dir/unload.log" >"$dir/unload.failures"
	new=$(LC_ALL=C comm -13 "$WORK/baseline.failures" "$dir/unload.failures" | wc -l)
	if grep -q '^BUILD FAILED' "$dir/run.log" "$dir/unload.log"; then
		echo "$id: DID NOT BUILD"
		survived=$((survived + 1))
	elif [ $first -eq 0 ] && [ $second -eq 0 ] && [ "$new" -eq 0 ]; then
		echo "$id: SURVIVED"
		survived=$((survived + 1))
	else
		echo "$id: KILLED ($(($(grep -c '^FAIL: ' "$dir/run.log") + new)) checks failed)"
	fi
}

# M1: a definition without a version never serves a reference to a version.
mutate M1 's/return symbol_name->unversioned;/return NULL;/'
# M2: a dlopen() puts what it loads in the global scope whatever its flags say.
mutate M2 's/\tif \(\(flags & RTLD_GLOBAL\) != 0\)\n\t(\tglobal_scope_add_group\(object\);\n)/$1/'
# M3: only an object without a version table has definitions without a version.
mutate M3 's/\(object->versym == NULL \|\| object->versym\[index\] <= VER_NDX_GLOBAL\)/object->versym == NULL/'
# M4: only an object with a version table has them.
mutate M4 's/\(object->versym == NULL \|\| object->versym\[index\] <= VER_NDX_GLOBAL\)/object->versym != NULL \&\& object->versym[index] <= VER_NDX_GLOBAL/'
# M5: a definition of another version is taken for one without a version.
mutate M5 's/ &&\n\t    \(object->versym == NULL \|\| object->versym\[index\] <= VER_NDX_GLOBAL\)\)/)/'
# M6: a definition without a version comes before the version in the same object.
mutate M6 's/\t\twanted->unversioned = symbol;/\t\treturn symbol;/'
# M7: a definition of the global scope does not serve an address.
mutate M7 's/(object != NULL; object = object->global_next\) \{\n\t\tsymbol = )lookup_for_reference\(/$1lookup_in_object_hashed(/'
# M8: one of the group of a dlopen() does not.
mutate M8 's/(continue;\n\n\t\tsymbol = )lookup_for_reference\(/$1lookup_in_object_hashed(/'
# M9: a thread-local reference of a dlopen() searches its group alone.
mutate M9 's/symbol = find_definition\(&symbol_name, version, owner\);/symbol = NULL;\n\tif (relocation_group == NULL) {\n\t\tsymbol = find_definition(&symbol_name, version, owner);\n\t} else {\n\t\tstruct rtld_object *member;\n\t\tfor (member = relocation_group; member != NULL && symbol == NULL; member = member->lookup_next) {\n\t\t\tsymbol = lookup_for_reference(member, &symbol_name, version);\n\t\t\t*owner = member;\n\t\t}\n\t}/'
# M10: the objects a dlopen() brought in do not search its group.
mutate M10 's/\trelocation_group = object;\n//'
# M11: the objects loaded with the program are not in the global scope.
mutate M11 's/\t\tglobal_scope_add\(object\);\n\t\tif \(object != main_object\)/\t\tif (object != main_object)/'
# M12: the mark of a hidden version is not looked at.
mutate M12 's/object->versym\[index\] <= VER_NDX_GLOBAL/(object->versym[index] & VER_NDX_MASK) <= VER_NDX_GLOBAL/'
# M13: the index 1 is taken for a version.
mutate M13 's/object->versym\[index\] <= VER_NDX_GLOBAL/object->versym[index] < VER_NDX_GLOBAL/'
# M14: an object's dependencies are loaded right after it (depth first).
mutate M14 's/(failed = parse_dynamic\(object\);\n\tif \(failed != 0\)\n\t\treturn NULL;\n)/$1\t(void)load_dependencies();\n/'
# M15: the program's dependencies come before the preloaded objects.
mutate M15 's/\tload_preload_objects\(\);\n\t\(void\)load_dependencies\(\);/\t(void)load_dependencies();\n\tload_preload_objects();\n\t(void)load_dependencies();/'
# M16: the dependencies of a loaded object are looked for again at each dlopen().
mutate M16 's/ \|\| object->needed_loaded\)/)/'
# M17: the dependencies of an object that dlopen() maps are not loaded.
mutate M17 's/status = load_dependencies\(\);/status = 0;/'
# M18: a lookup in an opened object goes down each library first (depth first).
mutate M18 's/(\tfor \(i = 0; i < current->needed_count)/\tlast = current;\n$1/; s/(needed->lookup_next = )NULL;/$1last->lookup_next;/'
# M19: it reaches only the libraries that the object names itself.
mutate M19 's/(\t\t)(last = lookup_walk_extend\(current, last\);\n\t\})/$1if (current == object)\n$1\t$2/'
# M20: it leaves out what an earlier lookup visited.
mutate M20 's/\tlookup_generation\+\+;\n//'
# M21: an object is not held while its constructors run.
mutate M21 's/\tobject->direct_refs\+\+;\n(\n\t\/\*\n\t \* Takes each object)/$1/; s/\tobject->direct_refs--;\n(\}\n\n\/\*\n \* Runs the constructors of an object,)/$1/'
# M22: RTLD_GLOBAL puts a new object in the global scope only after its constructors.
mutate M22 's/(\tif \(\(flags & RTLD_GLOBAL\) != 0\)\n\t\tglobal_scope_add_group\(object\);\n)(\n\t\/\*\n\t \* Runs the constructors that have not run.*?\n\t\tinitialize_group\(object\);\n)/$2$1/s'
# M23: RTLD_GLOBAL does not promote an object that was loaded before.
mutate M23 's/(loaded:\n.*?if \(\(flags & RTLD_GLOBAL\) != 0)\)/$1 && !present)/s'
# M24: RTLD_GLOBAL promotes the object and not what it needs.
mutate M24 's/member != NULL; member = member->lookup_next\)\n\t\tglobal_scope_add\(member\);/member == object; member = member->lookup_next)\n\t\tglobal_scope_add(member);/'
# M25: an object that is unloaded stays in the global scope.
mutate M25 's/\tglobal_scope_remove\(object\);\n/\t(void)global_scope_remove;\n/'
# M26: an object joins the global scope at its front.
mutate M26 's/\tobject->global_next = NULL;\n\tif \(global_last != NULL\)\n.*?global_last = object;/\tobject->global_next = global_first;\n\tglobal_first = object;\n\tif (global_last == NULL)\n\t\tglobal_last = object;/s'
# M27: the group of a dlopen() is not searched.
mutate M27 's/object = relocation_group; object != NULL;/object = NULL; object != NULL;/'
# M28: the group is searched before the global scope.
mutate M28 's/\t\/\* The global scope, in its order\. \*\/\n/\tfor (object = relocation_group; object != NULL; object = object->lookup_next) {\n\t\tsymbol = lookup_for_reference(object, symbol_name, version);\n\t\tif (symbol != NULL) {\n\t\t\t*owner = object;\n\t\t\treturn symbol;\n\t\t}\n\t}\n$&/'
# M29: the loader joins the global scope when it is opened by name.
mutate M29 's/\tif \(object == interpreter_object\)\n\t\treturn;\n\n\t\/\* One already there/\t\/* One already there/'
# M30: dlvsym() takes a definition without a version from an object with versions.
mutate M30 's/\tif \(object->versym != NULL\)\n\t\treturn NULL;\n//'
# M31: dlvsym() never takes a definition without a version.
mutate M31 's/return symbol_name->unversioned;(\n\}\n\n\/\*\n \* Looks a name up in one object, computing)/return NULL;$1/'
# M32: RTLD_DEFAULT does not look at who calls.
mutate M32 's/return object->group;/return NULL;/'
# M33: RTLD_DEFAULT searches the group of the caller before the global scope.
mutate M33 's/\t\tresult = lookup_global_optional\(name, version, &found\);\n(\n\t\t\/\* Then the group.*?\n\t\t\}\n)/\t\tfound = 0;\n$1\t\tif (!found)\n\t\t\tresult = lookup_global_optional(name, version, &found);\n/s'
# M34: a group keeps naming an object that was unloaded.
mutate M34 's/member->group = member;/(void)0;/'
# M35: the end of the global scope is not moved when the last object leaves.
mutate M35 's/\tif \(global_last == object\)\n\t\tglobal_last = previous;\n//'
# M36: a destructor's call is not taken to come from its object.
mutate M36 's/if \(!object->active\)\n\t\t\tcontinue;\n\n\t\tcontains = object_contains\(object, \(uintptr_t\)caller/if (!object->active || object->unloading)\n\t\t\tcontinue;\n\n\t\tcontains = object_contains(object, (uintptr_t)caller/'

# M37: a thread does not wait for the constructors another thread runs.
mutate M37 's/while \(object->initializer != 0\) \{\n\t\t\/\* Goes on/while (0) {\n\t\t\/* Goes on/'
# M38: the end of a constructor wakes nobody.
mutate M38 's/\(void\)syscall6\(KERN_SYS_usync, \(uintptr_t\)&initialization_sequence,\s+KERN_USYNC_WAKE.*?;/(void)0;/s'
# M39: a ring of threads that wait for each other is not seen.
mutate M39 's/\t\towner = waiter->object->initializer;\n/\t\treturn 1;\n/'
# M40: only the object asked for is taken, not its group.
mutate M40 's/member = member->lookup_next\) \{\n\t\t\t\/\* The program/member = NULL) {\n\t\t\t\/* The program/'
# M41: a member of the group that no thread runs is not looked at.
mutate M41 's/(\t\t\tif \(member == main_object\)\n\t\t\t\tcontinue;\n)/$1\t\t\tif (member != object && member->initializer == 0)\n\t\t\t\tcontinue;\n/'
# M42: a thread waits for the thread that starts the program.
mutate M42 's/\tif \(object->group == NULL && owner == startup_thread\)\n\t\treturn 0;\n//'
# M43: the child of a fork keeps the threads of the constructors as they were.
mutate M43 's/if \(object->initializer == 0\)\n\t\t\tcontinue;\n/if (object != NULL)\n\t\t\tcontinue;\n/'
# M44: a destructor at exit starts a finalized object again.
mutate M44 's/if \(!present \|\| !process_finalized\)/if (present >= 0)/'
# M45: a dlopen() of a loaded object starts nothing.
mutate M45 's/if \(!present \|\| !process_finalized\)/if (!present)/'
# M46: a thread claims an object before what it needs has started.
mutate M46 's/(\t\/\* Starts what the object needs first[^\n]*\n\tif \(!object->initialized\) \{\n)/\tif (object->initializer != 0) {\n\t\treleased = wait_for_initialization(object);\n\t\treturn released;\n\t}\n$1/; s/(object->initialization_mark = walk;\n)/$1\t\tobject->initializer = loader_lock_owner;\n/; s/(if \(object->init == 0 && object->init_count == 0\))\n\t\treturn released;/$1 {\n\t\tobject->initializer = 0;\n\t\treturn released;\n\t}/'
# M47: an object joins the initialization order after its constructors.
mutate M47 's/(\tobject->init_prev = initialization_tail;\n.*?\tinitialization_tail = object;\n)(.*?if \(object->init == 0 && object->init_count == 0\))\n\t\treturn released;(.*?\tobject->initializer = 0;\n)/$2 {\n$1\t\treturn released;\n\t}$3$1/s'
# M48: exit() finalizes an object whose constructors still run.
mutate M48 's/\twhile \(object != NULL && object->initializer != 0\)\n\t\t\tobject = object->init_prev;\n//'
# M49: the child of a fork finalizes what another thread had not started up.
mutate M49 's/\t\t\tremove_initialization_record\(object\);\n\t\t\tobject->initializer = 0;/\t\t\tobject->initializer = 0;/'
# M50: a dlopen() runs the program's constructors early.
mutate M50 's/if \(member == main_object\)\n\t\t\t\tcontinue;/if (member == NULL)\n\t\t\t\tcontinue;/'
# M51: an object found by its file under another name counts as new.
mutate M51 's/\*present = !object->loading;/*present = 0;/'
# M52: no binding of a reference is recorded.
mutate M52 's/if \(owner == object \|\| owner->permanent\)/if (owner != NULL)/'
# M53: no binding of a thread-local reference is.
mutate M53 's/status = remember_binding\(object, \*owner\);/status = 0;/'
# M54: an object never unloaded does not keep what it uses.
mutate M54 's/if \(object->permanent \|\| object->direct_refs != 0\)\n\t\t\tlast = mark_add/if (object->direct_refs != 0)\n\t\t\tlast = mark_add/'
# M55: what is used is not found again after a destructor.
mutate M55 's/\t(while \(!process_finalized\) \{\n)(\t\t\/\* Finds what is used now[^\n]*\n\t\tmark_used_objects\(\);\n)/\tmark_used_objects();\n\t$1/'
# M56: two threads, or a destructor and its dlclose(), may unload at once.
mutate M56 's/\tif \(unload_thread != 0\)\n\t\treturn;\n//'
# M57: an object on its way out is unmapped though something uses it again.
mutate M57 's/if \(object->active && object->lookup_mark != lookup_generation\)\n\t\t\t\trelease_object/if (object->active \&\& (object->lookup_mark != lookup_generation || object->unloading))\n\t\t\t\trelease_object/'
# M58: a dlclose() unloads once exit() runs the destructors too.
mutate M58 's/while \(!process_finalized\)/while (1)/'
# M59: an object is unmapped as soon as its destructors have run.
mutate M59 's/(\t\t\tfinalize_unused_object\(object\);\n)/$1\t\t\trelease_object(object);\n/'
# M60: the group of an object on its way out stays until it is unmapped.
mutate M60 's/search it no more\. \*\/\n\tforget_group\(object\);\n/search it no more. *\/\n/'
# M61: the child of a fork keeps the parent's thread that unloads.
mutate M61 's/\tif \(unload_thread == parent\)\n\t\tunload_thread = child;\n\telse\n\t\tunload_thread = 0;\n//'
# M62: what a failed dlopen() mapped stays.
mutate M62 's/if \(member->active && member->loading\)\n\t\t\trelease_object\(member\);/if (member->active \&\& member->loading)\n\t\t\t(void)0;/'
# M63: a failure that a lookup only records is not looked at during relocation.
# The check before a value is written and the one after the object is relocated
# back each other up: either alone makes the load fail.
mutate M63 's/\tif \(load_failure_pending\)\n\t\treturn -1;\n\t\*where = value;/\t*where = value;/; s/if \(status != 0 \|\| load_failure_pending\)\n\t\tgoto release;\n\tload_recoverable = 0;/if (status != 0)\n\t\tgoto release;\n\tload_recoverable = 0;/'
# M64: a failed load keeps the descriptor of its file.
mutate M64 's/(close_file:\n)\t\(void\)syscall6\(KERN_SYS_close[^\n]*\n/$1/'
# M65: what a dlopen() loaded stays marked as loading.
mutate M65 's/\t\t__atomic_store_n\(&member->loading, 0U, __ATOMIC_RELEASE\);\n//'
# M66: a failed load joins the global scope first.
mutate M66 's/(release:\n\tload_recoverable = 0;\n)/$1\tif (object != NULL) {\n\t\tlookup_group(object);\n\t\tglobal_scope_add_group(object);\n\t}\n/'
# M67: the header's address is taken from an empty segment.
mutate M67 's/\t\t    object->phdr\[i\]\.p_memsz == 0 \|\|\n//'
# M68: the overlap of load segments is computed with an empty one.
mutate M68 's/ \|\| phdr\[j\]\.p_memsz == 0//'

echo "$n mutations, $survived not killed"
[ "$survived" -eq 0 ] || exit 1
exit 0
