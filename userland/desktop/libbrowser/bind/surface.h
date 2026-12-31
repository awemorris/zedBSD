/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The types of the table that describes the interfaces the window's global
 * object holds without the prelude: bind/surface.inc, which
 * tools/gen-surface.py writes, fills arrays of these, and bind/surface.c
 * reads them to make an interface object and its prototype when a page first
 * uses the name.
 */

#ifndef KEILAND_BROWSER_BIND_SURFACE_H
#define KEILAND_BROWSER_BIND_SURFACE_H

#include "vm/vm.h"

#include <stdint.h>

/*
 * What a member of an interface does when it is used.  A stub throws a
 * TypeError, as a member of an interface with no object does in any
 * environment; native calls a C function; script calls the implementation
 * the interface's script group gives; array is the realm's own
 * Array.prototype function of the member's name (entries, keys, values,
 * forEach and @@iterator of an interface that iterates its indexed values).
 * A constant has no behavior to give: its behavior is SURFACE_NATIVE with no
 * function, and is not read.
 */
enum surface_behavior {
	SURFACE_STUB,
	SURFACE_NATIVE,
	SURFACE_SCRIPT,
	SURFACE_ARRAY
};

/*
 * Where a member is and what it is: the prototype's attribute (read-only,
 * writable, or read-only with a setter that assigns the value to the
 * attribute that forward names of the object the getter gives), operation or
 * constant, or the interface object's attribute, operation or constant.
 */
enum surface_member_kind {
	SURFACE_ATTRIBUTE,
	SURFACE_ATTRIBUTE_WRITABLE,
	SURFACE_ATTRIBUTE_FORWARD,
	SURFACE_OPERATION,
	SURFACE_CONSTANT,
	SURFACE_STATIC_ATTRIBUTE,
	SURFACE_STATIC_OPERATION,
	SURFACE_STATIC_CONSTANT
};

/*
 * The well-known symbol a member is keyed by, when it is not keyed by its
 * name.
 */
enum surface_symbol {
	SURFACE_SYMBOL_NONE,
	SURFACE_SYMBOL_ITERATOR,
	SURFACE_SYMBOL_ASYNC_ITERATOR,
	SURFACE_SYMBOL_UNSCOPABLES
};

/*
 * The type of an attribute as a value of it is converted to it (WebIDL's
 * conversions): the typedefs of the observed table are resolved, and a type
 * that is not one of these (an interface but Element, an enumeration, a union,
 * a sequence, a promise) is SURFACE_IDL_OTHER.  An operation and a constant have
 * SURFACE_IDL_NONE.
 */
enum surface_idl {
	SURFACE_IDL_NONE,
	SURFACE_IDL_BOOLEAN,
	SURFACE_IDL_BYTE,
	SURFACE_IDL_OCTET,
	SURFACE_IDL_SHORT,
	SURFACE_IDL_UNSIGNED_SHORT,
	SURFACE_IDL_LONG,
	SURFACE_IDL_UNSIGNED_LONG,
	SURFACE_IDL_LONG_LONG,
	SURFACE_IDL_UNSIGNED_LONG_LONG,
	SURFACE_IDL_FLOAT,
	SURFACE_IDL_UNRESTRICTED_FLOAT,
	SURFACE_IDL_DOUBLE,
	SURFACE_IDL_UNRESTRICTED_DOUBLE,
	SURFACE_IDL_DOMSTRING,
	SURFACE_IDL_USVSTRING,
	SURFACE_IDL_BYTESTRING,
	SURFACE_IDL_EVENT_HANDLER,
	SURFACE_IDL_ANY,
	SURFACE_IDL_ELEMENT,
	SURFACE_IDL_OTHER,
	/* The enumeration TaskPriority, whose values a member of an init is checked against. */
	SURFACE_IDL_TASK_PRIORITY,
	/* Promise<any>: a value that is not a promise is made one. */
	SURFACE_IDL_PROMISE,
	/* AudioBuffer: a member of an init that must be one. */
	SURFACE_IDL_AUDIO_BUFFER,
	/* GPUError: a member of an init that must be one. */
	SURFACE_IDL_GPU_ERROR
};

/*
 * What a global name is: an interface object, a namespace object, or
 * another name of the object of the interface (or global) it names.
 */
enum surface_type {
	SURFACE_INTERFACE,
	SURFACE_NAMESPACE,
	SURFACE_ALIAS
};

/*
 * When the object of a name is made: at the first use of the name, or when
 * the window is installed (an interface whose objects the window makes
 * already, or a descendant of one).
 */
enum surface_mode {
	SURFACE_LAZY,
	SURFACE_EAGER
};

/*
 * How new works on an interface: it is refused, it makes an event from an
 * init dictionary, it calls a C function, or it calls the implementation
 * of a script group.
 */
enum surface_construct {
	SURFACE_CONSTRUCT_ILLEGAL,
	SURFACE_CONSTRUCT_EVENT,
	SURFACE_CONSTRUCT_NATIVE,
	SURFACE_CONSTRUCT_SCRIPT
};

/*
 * Which objects have the interface's prototype: none (so a member of it
 * may be a stub), objects that the window wraps from the document's nodes
 * and the like, or objects the window already makes with a prototype that
 * the table takes over.
 */
enum surface_instances {
	SURFACE_INSTANCES_NONE,
	SURFACE_INSTANCES_WRAP,
	SURFACE_INSTANCES_EXISTING
};

/*
 * What a number in the table is the number of: nothing, an index of the
 * binding's interfaces (BIND_...), a surface number, or an index of
 * surface_globals[].
 */
enum surface_parent {
	SURFACE_PARENT_OBJECT,
	SURFACE_PARENT_BIND,
	SURFACE_PARENT_SURFACE,
	SURFACE_PARENT_GLOBAL
};

/*
 * One member of an interface: a row of surface_members[].
 *
 * An interface's members are the prototype's, then the interface object's,
 * each in the order the observed surface lists them; the constructor is not
 * a member.
 */
struct surface_member {
	const char *name;      /* the property's name; "@@iterator" and the like when keyed by a symbol */
	uint8_t kind;          /* enum surface_member_kind */
	uint8_t behavior;      /* enum surface_behavior */
	uint8_t symbol;        /* enum surface_symbol */
	uint8_t idl;           /* an attribute's type, enum surface_idl; SURFACE_IDL_NONE for an operation and a constant */
	uint8_t nullable;      /* 1 if an attribute's type is nullable */
	uint8_t group;         /* SURFACE_SCRIPT: the number of the script group that implements the member; 0 otherwise */
	uint16_t length;       /* an operation's length; 0 otherwise */
	double constant;       /* a constant's value; 0 otherwise */
	const char *forward;   /* SURFACE_ATTRIBUTE_FORWARD: the name of the attribute the setter assigns to; NULL otherwise */
	vm_native getter;      /* SURFACE_NATIVE: the function (the method, or the attribute's getter); NULL otherwise */
	vm_native setter;      /* SURFACE_NATIVE and SURFACE_ATTRIBUTE_WRITABLE: the setter (SURFACE_ATTRIBUTE_FORWARD has none: the forwarding is the same for all); NULL otherwise */
};

/*
 * One name the table holds: a row of surface_interfaces[]; its place in the
 * array is its surface number.
 *
 * parent says what the prototype's parent is (what the number means is
 * parent_kind's): SURFACE_PARENT_OBJECT is Object.prototype; for an alias
 * it says what the alias names.  existing says the same of the prototype an
 * interface of existing objects takes (SURFACE_PARENT_BIND: the prototype
 * of that BIND_ interface; SURFACE_PARENT_GLOBAL: the prototype of the
 * object of that global); SURFACE_PARENT_OBJECT when it takes none.
 */
struct surface_interface {
	const char *name;           /* the global name; also the class name and Symbol.toStringTag */
	uint8_t type;               /* enum surface_type */
	uint8_t mode;               /* enum surface_mode */
	uint8_t construct;          /* enum surface_construct */
	uint8_t instances;          /* enum surface_instances */
	uint8_t parent_kind;        /* enum surface_parent */
	uint8_t group;              /* the number of the script group the constructor uses, or else the only one the members use; 0 when none */
	uint8_t existing_kind;      /* enum surface_parent */
	int32_t parent;             /* a BIND_ index, a surface number, or an index of surface_globals[], by parent_kind */
	int32_t existing;           /* the same, by existing_kind */
	uint16_t length;            /* the interface object's length */
	vm_native construct_native; /* SURFACE_CONSTRUCT_NATIVE: the constructor; NULL otherwise */
	const char *event_parent;   /* SURFACE_CONSTRUCT_EVENT: the name of the parent interface, whose construction and init members come first; NULL otherwise */
	uint32_t first_member;      /* the index in surface_members[] of the first member */
	uint32_t member_count;      /* how many members there are */
};

/*
 * One global name in the observed order: a row of surface_order[], which
 * lists every name the observed global object has.  number is the surface
 * number of a name the table holds, and -1 of any other (a name the window
 * makes by other means, which the ordering only moves).
 */
struct surface_order {
	const char *name; /* a global name */
	int32_t number;   /* a surface number, or -1 */
};

/*
 * The interface of the objects of an SVG element: a row of surface_svg_tags[]
 * (by the element's local name; the number is a surface number).
 */
struct surface_svg_tag {
	const char *name; /* the element's local name */
	uint32_t number;  /* the surface number of the interface of its objects */
};

/*
 * A function the table made for a member of an interface (an attribute's
 * getter or setter, an operation) and an interface object made by this table's
 * constructor keep in their data the surface number of the interface and the
 * index of the member among the interface's members, so that one native can
 * serve every member.  The interface object's index is 0.  This reads them
 * from the native that is running: 0, or EINVAL when the data is none of the
 * table's.
 */
int bind_surface_callee(const struct vm_realm *realm, uint32_t *number, uint32_t *index);

/* The entry of a surface number; NULL when the number is out of range. */
const struct surface_interface *bind_surface_entry(uint32_t number);

/* The member of an entry by its index among the entry's members; NULL when the index is out of range. */
const struct surface_member *bind_surface_entry_member(const struct surface_interface *entry, uint32_t index);

#endif
