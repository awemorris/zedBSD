# Script values in the browser's C code

Status: design

This document is for anyone who writes or changes C in the browser engine
([libbrowser](../../userland/desktop/libbrowser/)) that touches a JavaScript
value: a built-in function, a DOM interface, an event, a timer. It says how
such code holds values so that the garbage collector can find them. The
functions are declared in [vm/gc.h](../../userland/desktop/libbrowser/vm/gc.h)
and [vm/core.h](../../userland/desktop/libbrowser/vm/core.h).

## What moves and what does not

The collector may **move** a cell, and it does not look at C variables. A C
variable that refers to a movable cell is therefore either known to the
collector, or out of date after the next collection.

| Moves | Does not move |
| --- | --- |
| objects, arrays, functions, promises, proxies | DOM nodes and other bodies behind an object |
| bigints, environments, accessors | realms, code, shapes |
| strings made while a script runs | property keys (`vm_key`), symbols, the strings `vm_string_fix` returned |

**Any call that allocates in the heap, reads or writes a property, converts a
value or calls a function may collect.** When unsure, assume that it does.
After such a call:

- a `vm_value` in a registered slot is right: the collector updated it;
- any other `vm_value` of a movable cell is wrong, and so is every pointer
  taken from one (`struct vm_object *`, an element's address, the characters
  of a string). Take the pointer again: `vm_object_of(value)`.

A `struct vm_string *` alone does not say that the string stays: some
functions still give out strings that move. Only an atom, or what
`vm_string_fix` (or one of the `vm_string_fixed_` functions) returned, may be
kept as a pointer, by a structure that keeps the cell alive as well.

A variable that never holds a cell (a number, a boolean, `undefined`), or only
one that does not move and is kept alive otherwise (an atom), needs no
registration, and its address may be given where a slot is asked for.

## A cell that stands for another

An object's cell can be given up for another one: when its elements or slots
outgrow it (`vm_object_replace`), and when a window's place is taken by
another object (`vm_realm_give_over`, `vm_realm_hand_on`,
`vm_object_stand_for`). The old cell is **stale**: a value that refers to it
stands for the cell in use, `vm_object_of` and `vm_object_now` report that
one, `vm_same_object` answers that the two are one, and the collector stores
the cell in use in the slots it visits.

- Read nothing of a stale cell but what [vm/vm.h](../../userland/desktop/libbrowser/vm/vm.h)
  lists. Above all, do not follow its internal value or its native
  operations: the collector no longer visits them.
- A replaced cell has the type and kind of the cell in use. A cell that a
  window was handed on by may not: take the object in use before the type or
  the kind tells a plain object from a Proxy.
- The identity that hashes an object goes with it to the cell in use.

### A frame's window

A script holds a frame's window as one object while the frame moves from page
to page. When a frame's new document is published
([bind/frame-resource.c](../../userland/desktop/libbrowser/bind/frame-resource.c)),
the engine chooses between two:

- The embedding page can reach the new document: the object that scripts
  hold becomes stale and stands for the new document's global. That object is
  the former document's own window where the embedding page could reach that
  document, or else the Proxy that has been following the frame. The former
  document's functions see the new window as their `window`.
- Otherwise the object goes on as a Proxy that follows the frame's window and
  gives what the embedding page may see of it.

## Registering

Register a variable at the head of the function, before it is used.

```c
static int
pair_make(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	vm_value first;
	vm_value pair;
	vm_key key;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The receiver is read after calls that may collect. */
	vm_pin_argument(realm->heap, &this_value);
	vm_pin_local(realm->heap, &first);
	vm_pin_local(realm->heap, &pair);

	/* The receiver's first, whatever its getter does. */
	key = vm_key_from_ascii(realm->heap, "first");
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	status = vm_property_get(realm, &this_value, key, &first);
	if (status != 0)
		return status;

	/* A new object that holds it. */
	status = vm_object_new(realm->heap, realm->object_prototype, &pair);
	if (status != 0)
		return status;
	status = vm_property_put(realm, &pair, key, &first);
	if (status != 0)
		return status;

	/* Succeeded: the object is the result. */
	*result = pair;
	return 0;
}
```

- `vm_pin_local` writes `undefined` into the variable, so it comes before the
  first assignment. `vm_pin_argument` keeps the value that is there.
- `args` needs no registration: the caller holds it.
- A parameter that is a `struct vm_object *` cannot be registered itself. Copy
  it into a `vm_value` at the head of the function and use only the copy:
  `kept = vm_value_cell(object); vm_pin_argument(heap, &kept);`.
- What a function gives through a `struct vm_object **` is good only until the
  next call that may collect. Put it into a registered variable at once.
- A **native** function (the five parameters above) that the engine calls may
  return without taking its registrations off. **Every other function** takes
  them off on all its ways out:

```c
	vm_value made;
	size_t mark;
	int status;

	mark = vm_pin_enter(heap);
	vm_pin_local(heap, &made);
	status = vm_array_new(heap, prototype, &made);
	if (status != 0)
		goto cleanup;
	...
	/* The result is written while made is still registered. */
	*result = made;
cleanup:
	vm_pin_leave(heap, mark);
	return status;
```

- A function that gives back an `int` may do both at once, where the value is a
  variable or a constant: `return vm_pin_return(heap, mark, status);`. There is
  no such function for other types: call `vm_pin_leave`, then return the value.
- C code does not call a native by its name, which would leave its
  registrations behind. Share a helper with it, or run it through
  `vm_native_run` (below).
- A node or another shared body that a called script could drop is kept with
  `vm_keep(&slot, node)` in a registered slot. The pointer is to the start of
  the cell, never into it.

### Running a native from C

Two natives that do the same thing share a helper: an ordinary function that
takes C values (an element, a number, a string's value), and takes its
registrations off. Each native reads its own arguments and calls it.

Only a native that passes on **the arguments it was itself given** runs the
other one, through `vm_native_run`, which takes off what the other leaves:

```c
	vm_value number;
	int status;

	vm_pin_local(realm->heap, &number);
	status = vm_native_run(realm, number_call, this_value, args, count, &number);
	if (status != 0)
		return status;
```

- The receiver need not be registered: `vm_native_run` holds it while the
  native runs. What it holds is its own copy: to use the receiver after the
  call, register your variable.
- The arguments are `args` as they were given, from any of them on
  (`args + 1, count - 1U` when `count` is not 0; with a count of 0 the native
  reads none, so the address may be the one past the last).
- The result is the function's own `result`, or a registered variable.
- It is counted as a call without a cover (below), whatever the caller keeps.
- `js_builtin_callee` still gives the caller's function, and `new.target` is
  the caller's: a native that reads either is not run this way.

### Bodies that an object owns

A body that an object owns is freed with its object, and a pointer to the body
does not keep the object. **Register the object for as long as the body, or
anything taken out of it, is used.** Here `owner` is a parameter of a function
that is no native:

```c
	/* The buffer and its bytes are freed with this object (made is registered as well). */
	mark = vm_pin_enter(heap);
	vm_pin_argument(heap, &owner);
	vm_pin_local(heap, &made);
	bytes = typed_buffer_of(owner)->data;
	status = vm_object_new(heap, prototype, &made);
	if (status == 0)
		bytes[0] = 0;
	...
	vm_pin_leave(heap, mark);
```

Without the registration of `owner` this may write to freed memory. Nothing
reads `owner` after `bytes` is taken, so the compiler need not keep it, and a
collection inside `vm_object_new` may then free the object with its bytes. When
the call between runs a script, take the pointer again as well: the script may
have replaced what it points to. (The receiver and the `args` of a native are held by its
caller; every other value is yours to register.)

### Slots and elements: part of the object's cell

The slots of an object's named properties and its elements are no body: they
are in the cell itself, behind the structure. An object that needs more room is
replaced by a larger cell, and a value that refers to the old one stands for
the new one (`vm_object_of`, `vm_object_now`). **The address that
`vm_object_elements` or `vm_object_slots` reports is therefore good only until
the next call that may collect, or that may give the object a property or an
element. Registering the object does not make it last longer: take the address
again after the call.** Here `array` is registered:

```c
	/* Wrong: elements is an address in the cell the array had before the call. */
	elements = vm_object_elements(vm_object_of(array));
	status = vm_object_new(heap, prototype, &made);
	if (status == 0)
		first = elements[0];

	/* Right: the array's cell is asked for again. */
	status = vm_object_new(heap, prototype, &made);
	if (status == 0)
		first = vm_object_elements(vm_object_of(array))[0];
```

For the same reason such an address is never given to a function that may
collect, as a list of arguments either: copy the values to registered slots, or
give the array (`vm_function_call_array`).

## Covers: the word that every fixed cell is kept

A cell that does not move (the right column of the table above) is held by its
address, and nothing in the code tells the collector that a C function will use
it again. The engine therefore counts, for every agent, the calls from C code
to a script or a native that are on the stack **without a cover**
(`uncovered` in `struct vm_agent`). Only where that count is 0 may such cells be
let go of. The engine counts today; the collector does not yet act on the count.

A **cover** (`struct vm_cover`) is the word of the C code from where a native,
or a piece of the host's work, begins to the call: *every cell that does not
move and that this code uses after the call is in a registered slot*
(`vm_keep`). A function that gives the word takes the cover as an argument and
hands it on:

```c
static int
list_each(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct vm_cover cover;
	struct list *list;
	vm_value kept;

	/* The list's body is used after the calls, so it is kept. */
	vm_pin_local(realm->heap, &kept);
	list = list_of(this_value);
	vm_keep(&kept, list);
	cover = vm_cover_native(realm, list_each);
	...
	status = vm_function_call_covered(cover, realm, &args[0], &vm_undefined_slot, &item, 1, &ignored);
```

- A native gets its cover from `vm_cover_native`, with its own name. A piece of
  the host's work (a timer, an event) gets one from `vm_cover_task_begin` and
  gives it back to `vm_cover_task_end` on every way out.
- The calls with a cover first are `vm_function_call_covered`,
  `vm_function_construct_covered`, `vm_function_call_array_covered`,
  `vm_generator_resume_covered`, `vm_generator_continue_covered`,
  `vm_run_jobs_covered`, `js_run_script_source_covered` and
  `js_module_graph_run_covered`. The names without `_covered` give no word, and
  neither does anything else that may run a script (`vm_property_get`,
  `vm_value_to_string`): under them nothing is let go of.
- `js_module_graph_run_covered` has ended the evaluation when it returns only if
  no module awaits at its top level. Otherwise it puts the promise of the end in
  its last argument, a slot the caller pinned, and the caller adds its reaction
  to that promise before the microtasks run.
- What is called, its `this` and the arguments are in slots that stay whatever
  the script does: a registered variable, or a slot or an argument the function
  was itself given; not a field of a cell, of a body or of a realm.
- A cover is never stored, neither in a structure nor in a variable that
  outlives the function, and it is not used on another thread.
- **When in doubt, give no cover** (`VM_COVER_NONE`, or the name without
  `_covered`). A cover that is forgotten, that belongs to a call that returned
  or that is used under a script only makes cells wait. A cover given although a
  cell is not kept lets that cell be freed while the function still uses it.

`vm_function_call`, `vm_function_construct` and `vm_function_call_array` are
macros, which tell the engine the name of the function that calls: the first
call without a cover is known by it (`blocker` in `struct vm_agent`). Their
address cannot be taken.

A counted call puts the counts back, as it returns, to what they were before it
(`vm_segment_leave`), so a wrong count made in it ends with it. Every check of
the counts is a `VM_COVER_CHECK`: it ends a test program (`VM_GC_TEST_STACK`)
and does nothing in any other, which goes on on the side that keeps cells:

- Where a piece of the host's work begins or ends with a call without a cover
  still counted and none running (`calls` is 0), one line is written and the
  count is made 0. While a call is counted as running, the count stays, and
  nothing is let go of.
- The cover of a piece of the host's work is no cover on another thread, and
  `vm_cover_task_end` there ends nothing. A native's cover that is used on
  another thread within such a piece of work ends a test program, but any other
  does not notice it: the rule above is the caller's to keep.

A realm that a callback set aside (`vm_incumbent_enter`) needs no slot: the
collector finds it until `vm_incumbent_leave`. Between the two the function
does not return, and the last one entered is the first one left.

## Slots for input and results

The core functions take the values they read as `const vm_value *` and write
their result through a `vm_value *`. Such an address is one of:

- a registered variable, or an element of a registered local array;
- for a value the function only reads, a variable that holds nothing the
  collector moves, as above (a number, an atom that is kept alive otherwise);
  never for a result;
- a field of a local structure, when the field is registered;
- a slot the function was itself given, passed on as it is: `result`, or
  `args + n` when `n < count` (there is no slot past the last argument; pass
  `&vm_undefined_slot` instead);
- `&vm_undefined_slot` or `&vm_null_slot`.

It is never the address of a field in a cell, in an object's body or in any
other memory from malloc: the script that runs may change the field or free
its owner. Copy the field into a registered variable first.

```c
	callback = timer->callback;			/* registered */
	status = vm_function_call(realm, &callback, &vm_undefined_slot, NULL, 0, &ignored);
```

A result nobody reads is still written, so `ignored` is registered too. The
result may share a variable with an input, but not with an element of `args`.

What a native puts in its own `result` is kept for as long as it runs, by the
call that runs it: a native may make an object there, unregistered, and go on.
After a failure the slot holds nothing.

### Keys

A `vm_key` is an atom, a symbol, or an array index as a number. The functions
compare it by its address, so another string names no property:
`vm_key_from_text` makes the key of a string, and `vm_to_key` that of any
value. A key never moves.

### Strings

A string that a script made, or that a conversion gave, moves like an object.
How a function takes and gives one says which kind it means:

| Written | What it is |
| --- | --- |
| `vm_value` | any string; the function that gets it holds it itself |
| `const struct vm_text *` | any string, to be read before anything may collect: `vm_text_of(value)` |
| `struct vm_string *` | only a string that stays where it is; `vm_text_of_string` reads it as a text |
| `vm_value *` | the slot a new string goes into |

| To | Call |
| --- | --- |
| convert any value (`ToString`) | `vm_value_to_string(realm, value, &string)` |
| join two strings | `vm_value_concat(realm, left, right, &joined)` |
| make one of characters whose number the script decides | `vm_value_from_units(realm, units, length, &string)` |
| make one of a few known characters | `vm_string_new_utf8`, `vm_string_new_latin1`, `vm_string_new_units`, `vm_string_new_unit` |
| make a property's key | `vm_key_from_text(heap, vm_text_of(string), &key)` |
| keep a name by its address | `vm_atom_from_text(heap, vm_text_of(string))` |
| keep a text by its address | `vm_string_fix(heap, string)` |

The first three throw: the `TypeError` of a symbol, whatever an object's own
methods throw, the `RangeError` of a string too long. The makers of the fourth
line report only that there is no memory. The last three make no cell that
moves, so the string and its characters are still good after them; what they
give is another string than the one they were given, unless that one stays
where it is already.

```c
	/* The value's string in the value's own place, then its key. */
	vm_pin_argument(realm->heap, &name);
	status = vm_value_to_string(realm, name, &name);
	if (status != 0)
		return status;
	status = vm_key_from_text(realm->heap, vm_text_of(name), &key);
```

A name that may be missing (`vm_function_debug_value`) is `VM_VALUE_EMPTY`,
not a null pointer: test for it before `vm_text_of`.

### Characters

The bytes or units given to a function that makes a string are read after its
allocation, which may collect. They are not the characters of a string that may
move, and not memory an object owns (the bytes of an `ArrayBuffer`) unless that
object is registered.

## Arrays from malloc

Register where the array's address and its count are kept. Each collection
reads both.

```c
	values = NULL;
	filled = 0;
	vm_pin_vector(heap, &pin, &values, &filled);	/* struct vm_pin_vector pin; size_t filled; */
	...
	values[filled] = item;				/* the value first, */
	filled++;					/* then the count */
	...
	filled = 0;					/* nothing to read */
	free(values);
```

An element of the array is not a result slot, even when it is registered: let
the function write to a registered variable, then copy the value into the
array and raise the count.

**Set the count to 0 before the memory is freed.** A count left behind makes
the next collection read freed memory. A `struct wb_vector` of values uses
`vm_pin_wb_vector`, and `wb_vector_release` empties it.

## Slots that outlive a call

A `vm_value` in a file's variable or a long-lived structure uses
`vm_pin_global` and `vm_unpin_global`. A structure with several slots gives
the collector a function that visits them (`vm_root_add`, `vm_root_remove`).
Take either off before the memory is freed.

Such a function may be called at the end of every callback, for the young cells
are copied then. One with very many slots may leave them out of a copy while
none of them refers to a young cell. It then has to look at them again after
each store into one, and also after each collection of all the cells, which may
put a young object in a slot whose object was replaced
(`bind_timers_trace` does so for the queue of the timers).

## Weak references

`WeakRef` and `FinalizationRegistry` are natives
([js/builtin_weakref.c](../../userland/desktop/libbrowser/js/builtin_weakref.c)).
Their targets are in weak tables, as the keys of a `WeakMap` are: the
collector stores the cell in use for a target that moved or was replaced, and
takes the entry out in the collection that finds the target dead.

- A script that made a `WeakRef`, or had the target from `deref()`, may count
  on the target until its job ends. `vm_kept_add` holds it that long. The list
  is emptied where no script runs: after a checkpoint ran the microtasks, and
  at the end of a round (`vm_pin_round_end`). C code that runs scripts from a
  loop of its own has to come by one of the two, or the targets never die.
- The collector calls no script. It counts the records whose targets died and
  puts the registry among those of the heap that wait for their calls
  (`vm_finalization_wait`), which are roots. The calls run in the realm of the
  cleanup function.
- `unregister` finds the records of a token by its hash (`js_collection_hash`,
  by what the object keeps through its moves). The collector knows nothing of
  the chains: a record whose token it emptied is taken out by the next
  `unregister` that comes by, or when the records are moved together. The room
  for the records becomes smaller once most of them are gone.
- The round makes the calls (`js_finalization_run_covered`) as a task of its
  own, ahead of the timers and for a bounded time; what is left is due in the
  next round. A loop that collects while it is idle works out its wait again
  after that, for the calls are due from then on.
- A realm that is retired takes its registries off the list: a frame or a page
  that is gone has no more calls. Neither has a registry that died itself.

## Writing a field

A store into a field of a cell or of a body that already exists tells the
collector:

```c
	vm_write(heap, state, &state->next, value);
```

A cell that was just made may be filled by plain assignment until the next
call that may collect. After copying many values, call `vm_write_range` once.

## Never

| Do not | Because |
| --- | --- |
| register a variable declared inside an inner block or a loop body | the variable ends before the registration; declare it at the head of the function |
| register the same variable again on each pass of a loop | the registrations pile up; register once, before the loop |
| register an array or a structure that has not been filled | the collector reads whatever is there; set every element first |
| leave the function by `return` or `longjmp` between enter and leave | the registrations stay and name dead variables |
| write `object->field = make(realm)` or `f(realm, value, make(realm))` | the address or the value may be taken before the call; use two statements |
| compare two objects by address, or use an address as a hash | use `vm_same_object` |
| keep the characters of a string over a call | keep the value registered and take `vm_text_of` again, or keep `vm_string_fix`'s string |

## Files with the older functions

A file that defines `VM_SLOT_API` before its first `#include` is written as
this document says, and the older functions (`vm_get`, `vm_call`,
`vm_object_create`, `vm_to_string`, `vm_heap_add_root`, `vm_string_tenure` and
the like) are not declared to it. A file without the definition still uses them. Follow the
file you are in, do not mix the two within one, and define `VM_SLOT_API` in
every new file.

## A new type of cell

A `struct vm_cell_type` says in its flags whether C code keeps its cells by
their address. The state behind an object and anything else the first section
calls never moved says `VM_CELL_FIXED` (or `VM_CELL_PRETENURE`, which also
makes the cells old at once). A type with neither flag is one of the script's:
its cells move, and C code holds them in registered slots only.

## Nesting in C

A script calls a script without nesting in C, by machine code as by the
interpreter. C nests where a native, a getter or a Proxy's trap calls a script
again, where Proxies stand in a chain, and where the parser, the compiler, JSON
and a pattern follow what is nested in their input. None of these has a limit by
count: the one limit is how much of the C stack is in use.

- A way from C into a script, a native or a trap asks `vm_stack_step` (outside
  `vm/`: `vm_stack_check`) first. It compares the bytes used since the base of
  the thread's stack with the heap's budget, half of a script thread's stack,
  and throws the RangeError of a stack overflow past it. New code that can
  nest without going through a call asks it too, before it goes on.
- A parse and a compile may use `JS_STACK_MOST_64` bytes from where they start
  (`js_stack_is_deep`), and a pattern `REGEXP_STACK_MOST_64`. They are counted
  from their start, so that a source is taken or refused alike on every thread.
- The other half of the stack is for what asks nobody: a parse, a pattern, the
  layout down to its deepest box, the collector.

A depth at which an overflow comes is not part of any contract. It differs
between machine code and the interpreter, and between compilers.

## The test build

An engine built with `-DVM_GC_TEST_STACK=1` in every file finds what was not
registered. It collects as the ordinary engine does until its environment has
`VM_GC_MOVE=1`; then a collection moves every cell that may move, and

- `VM_GC_MOVE_STACK=5` makes the C stack keep nothing but the cells that never
  move, so that a local variable nobody registered refers to a dead cell,
  whose bytes are overwritten (`VM_GC_MOVE_DEAD=1`). A forgotten `vm_keep` is
  not found so, as the stack keeps what it should have kept;
  `VM_GC_MOVE_STACK=7` makes the stack keep nothing at all, and stops code
  that is right as long as the stack is scanned;
- the heap collects only where a value has to be registered: where a cell that
  may move is made, and where an object or a table grows
  (`VM_HEAP_GROW_POINT`); never where a cell that does not move is made;
- `VM_GC_MOVE_FIRST=N` puts the first collection after N allocated bytes, and
  without `VM_GC_MOVE_EVERY` a short script has only that one. Running a
  script over many N meets many places; each N fails the same way every time.

Such a build ends the program, with `VM_GC_MOVE` or without, when a place that
may collect is reached between `vm_no_gc_begin` and `vm_no_gc_end`, and when a
cell that never moves is made on a thread that has no turn at the heap. Build
it with the address sanitizer as well: the report says where a dead cell was
touched. What it finds is what the program ran while a collection came: a run
without a failure says nothing of the other paths.
