#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""Makes the C tables of the interfaces the window's global object holds without a prelude.

  gen-surface.py            write bind/surface.inc
  gen-surface.py --check    write nothing; compare it with the committed one
  gen-surface.py --bind DIR work in DIR instead of bind/ (for a test that changes the inputs)

bind/surface.inc is made from two files of bind/ and one it only reads:

  surface-chrome.tsv   what a browser's global object has (names, their order, the members of each
                       interface, lengths, constants), one fact per row: G, I, P and S rows
  surface-expose.tsv   what zedBSD does with each interface: X rows (eager or lazy, how it is
                       constructed, whether objects of it exist), M rows (what a member does), R rows
                       (where the prototype's parent comes from) and T rows (which SVG element an
                       interface's objects are)
  internal.h           read for the BIND_ names that the R and X rows may use

An M row's script:<group> names the group that implements the member, which may differ from the group of the
interface's constructor.  An interface no script constructs has the group its members use, when they use one.

Both .tsv files start with a comment that gives the form of their rows.  The output is committed; the
build does not run this script.  The rules the inputs must keep, each of which this script checks:

  1. A member that has no M row is a stub (a call throws a TypeError) only on the prototype of an
     interface that has no objects ("none").
  2. An interface whose objects exist ("wrap") has no stub member: each member is native, script or absent.
  3. A static member (an interface object's attribute or operation) is never a stub.
  4. An interface that can be made with new is not constructed as illegal, but the ones NEW_REFUSED names.
  5. A parent named by surface: is in the table, one named by bind: is in internal.h, one named by
     global: is in GLOBAL_PARENTS.
  6. An alias names a table interface or a global of GLOBAL_PARENTS (the object itself, not a copy).
  7. An interface of "existing" objects takes an existing prototype (bind:BIND_X or global:name) and has
     no stub member; one that reads a global's prototype is eager.
  8. The parent of an eager interface that the table holds is eager, and the parents never form a loop.
  9. An interface that can be made with new, a namespace and an interface of existing objects has no stub.
     An M row's array (the realm's Array.prototype method of the name) is only for the operations entries, keys,
     values, forEach and @@iterator of an interface whose prototype has a length attribute (a value iterable).
 10. A member named @@iterator or @@asyncIterator or @@unscopables is a symbol-keyed member (@@toStringTag
     is not written: every interface has it).
 11. A local name of an SVG element (a T row) names an interface of the table whose objects exist ("wrap")
     and whose parents lead to an SVG interface of the binding (BIND_SVG_...); a local name has one interface.
 12. An event's construct, event:<name>, names its parent interface (the one of the table or of internal.h
     whose construction and init members come first), and the parents lead to the binding's Event or UIEvent.
     An interface the generic constructor makes or whose attributes bind_surface_event_get reads has, with its
     parents in the table, at most EVENT_SLOTS attributes, each of a type bind/surface-event.c handles.
 13. The number of an interface and of a member among its interface's members fit the data of a function.

--check exits 0 if the file is as the script would write it, 1 if it differs, and 2 if an input is wrong
(a message `gen-surface: <why>` goes to the standard error).  Writing the file also touches bind/surface.c,
when it exists, so that a build that looks at the times of the .c and .h files rebuilds.
"""

import os
import re
import sys

LIBBROWSER = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))

# The constructors that the prelude defines and that the table may name as a parent (R: global:) or as the
# target of an alias.
GLOBAL_PARENTS = ("AbortController", "AbortSignal", "Animation", "CSSRule", "Credential", "MutationObserver", "URL")

# The interfaces that a browser can make with new but whose objects this one never has: the engine sends no touch
# events, so only the interfaces are given (a page that looks for them finds them), and new is refused.
NEW_REFUSED = ("TouchEvent", "Touch")

# The interfaces of the binding an event of the table may be built on: the ones the generic constructor makes.
EVENT_ROOTS = ("BIND_EVENT", "BIND_UI_EVENT")

# How many attribute values an event holds (BIND_EVENT_SURFACE_SLOTS of bind/internal.h).
EVENT_SLOTS = 4

# The types bind/surface-event.c converts and gives a default for; an Element or another interface only when nullable.
EVENT_TYPES = ("SURFACE_IDL_BOOLEAN", "SURFACE_IDL_DOMSTRING", "SURFACE_IDL_USVSTRING", "SURFACE_IDL_UNSIGNED_SHORT",
               "SURFACE_IDL_TASK_PRIORITY", "SURFACE_IDL_ANY", "SURFACE_IDL_PROMISE", "SURFACE_IDL_AUDIO_BUFFER",
               "SURFACE_IDL_DOUBLE", "SURFACE_IDL_GPU_ERROR")
EVENT_NULLABLE_TYPES = ("SURFACE_IDL_ELEMENT", "SURFACE_IDL_OTHER")

# The double attributes of events whose member of the init is a required one: bind/surface-event.c refuses an init
# without a double and gives no default for one, so a double of an event is taken only when it is listed here.
EVENT_REQUIRED_DOUBLES = (("AudioProcessingEvent", "playbackTime"),)

# The bounds of the number of an interface and of a member in the data of a function: the upper and the lower half of an int32.
INTERFACE_LIMIT = 0x8000
MEMBER_LIMIT = 0x10000

# The well-known symbols a member may be keyed by, as the C enumerators name them.
SYMBOLS = {"iterator": "SURFACE_SYMBOL_ITERATOR", "asyncIterator": "SURFACE_SYMBOL_ASYNC_ITERATOR",
           "unscopables": "SURFACE_SYMBOL_UNSCOPABLES"}

# The operations of a value iterable that are Array.prototype's own (the behavior array).
ARRAY_OPERATIONS = ("entries", "keys", "values", "forEach", "@@iterator")

# The observed member kinds, as the C enumerators name them: the prototype's (P rows) and the interface object's (S rows).
PROTOTYPE_KINDS = {"attr": "SURFACE_ATTRIBUTE", "attr-rw": "SURFACE_ATTRIBUTE_WRITABLE", "op": "SURFACE_OPERATION",
                   "const": "SURFACE_CONSTANT"}
STATIC_KINDS = {"sattr": "SURFACE_STATIC_ATTRIBUTE", "sop": "SURFACE_STATIC_OPERATION", "const": "SURFACE_STATIC_CONSTANT"}

# The typedefs of the types in surface-chrome.tsv (which keeps the types of the specifications as they are), as the specifications define them.
TYPEDEFS = {
    "DOMHighResTimeStamp": "double", "EpochTimeStamp": "unsigned long long", "Millisecond": "unsigned long long",
    "Megabit": "unrestricted double", "GPUSize64Out": "unsigned long long", "GPUSize32Out": "unsigned long",
    "GPUIntegerCoordinateOut": "unsigned long", "GPUFlagsConstant": "unsigned long", "CSSOMString": "DOMString",
    "EventHandler": "EventHandlerNonNull?", "MediaProvider": "(MediaStream or MediaSource or Blob)",
    "CSSNumberish": "(double or CSSNumericValue)",
    "ArrayBufferView": "(Int8Array or Int16Array or Int32Array or Uint8Array or Uint16Array or Uint32Array or Uint8ClampedArray or "
                       "BigInt64Array or BigUint64Array or Float32Array or Float64Array or DataView)",
}

# The types a value is converted to as the specification of WebIDL says, as the C enumerators name them; any other type (an interface,
# an enumeration, a union, a sequence, a promise) is SURFACE_IDL_OTHER.
IDL_TYPES = {
    "boolean": "SURFACE_IDL_BOOLEAN", "byte": "SURFACE_IDL_BYTE", "octet": "SURFACE_IDL_OCTET", "short": "SURFACE_IDL_SHORT",
    "unsigned short": "SURFACE_IDL_UNSIGNED_SHORT", "long": "SURFACE_IDL_LONG", "unsigned long": "SURFACE_IDL_UNSIGNED_LONG",
    "long long": "SURFACE_IDL_LONG_LONG", "unsigned long long": "SURFACE_IDL_UNSIGNED_LONG_LONG", "float": "SURFACE_IDL_FLOAT",
    "unrestricted float": "SURFACE_IDL_UNRESTRICTED_FLOAT", "double": "SURFACE_IDL_DOUBLE",
    "unrestricted double": "SURFACE_IDL_UNRESTRICTED_DOUBLE", "DOMString": "SURFACE_IDL_DOMSTRING", "USVString": "SURFACE_IDL_USVSTRING",
    "ByteString": "SURFACE_IDL_BYTESTRING", "EventHandlerNonNull": "SURFACE_IDL_EVENT_HANDLER", "any": "SURFACE_IDL_ANY",
    "Element": "SURFACE_IDL_ELEMENT", "TaskPriority": "SURFACE_IDL_TASK_PRIORITY", "Promise<any>": "SURFACE_IDL_PROMISE",
    "AudioBuffer": "SURFACE_IDL_AUDIO_BUFFER",
    "GPUError": "SURFACE_IDL_GPU_ERROR",
}

# The read-only attributes that have a setter (the attributes with [PutForwards]): the setter assigns the value to the attribute of the
# object the getter gives that has this name, so the member is not an attribute that a value is assigned to as it is.
PUT_FORWARDS = {("HTMLMediaElement", "controlsList"): "value", ("CSSMarginRule", "style"): "cssText"}

IDENT = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")
NUMBER = re.compile(r"-?[0-9]+(\.[0-9]+)?([eE][-+]?[0-9]+)?")
GROUP = re.compile(r"[a-z][a-z0-9-]*")
SOURCE_COMMENT = """/*
 * Values referenced: the global names, their order and the members of
 * their prototypes as Chromium 156 (Linux, headless) reports them through
 * Object.getOwnPropertyNames; the names are those of the WHATWG and W3C
 * specifications that define the interfaces.
 */
"""


class InputError(Exception):
    pass


def fail(where, why):
    raise InputError("%s: %s" % (where, why))


def read_rows(path):
    """Returns [(line number, [fields])] of the rows of a .tsv file (comment and empty lines left out)."""
    try:
        with open(path, "rb") as stream:
            text = stream.read().decode("utf-8")
    except (OSError, UnicodeDecodeError) as error:
        fail(os.path.basename(path), "cannot read: %s" % error)
    rows = []
    for number, line in enumerate(text.split("\n"), 1):
        if line == "" or line.startswith("#"):
            continue
        rows.append((number, line.split("\t")))
    return rows


def read_binds(path):
    """Returns the set of the BIND_ names of the enum in internal.h that stand for an interface."""
    try:
        with open(path, "rb") as stream:
            text = stream.read().decode("utf-8")
    except (OSError, UnicodeDecodeError) as error:
        fail(os.path.basename(path), "cannot read: %s" % error)
    found = re.search(r"enum\s+bind_interface_index\s*\{(.*?)\}", text, re.S)
    if found is None:
        fail(os.path.basename(path), "the enum bind_interface_index is not there")
    names = set(re.findall(r"\bBIND_[A-Z0-9_]+\b", found.group(1)))
    names.discard("BIND_INTERFACES")
    return names


def read_chrome(path):
    """Returns (globals, interfaces) of surface-chrome.tsv.

    globals is [(name, type)] in the observed order; interfaces is {name: dict} of the I rows, each with
    the lists 'proto' and 'static' of its P and S rows [(member, kind, value, type)].
    """
    name = os.path.basename(path)
    globals_ = []
    seen = {}
    interfaces = {}
    for number, f in read_rows(path):
        where = "%s:%d" % (name, number)
        kind = f[0]
        if kind == "G":
            if len(f) != 5:
                fail(where, "a G row has 5 fields")
            if f[1] in seen:
                fail(where, "G %s twice" % f[1])
            if not f[2].isdigit() or int(f[2]) != len(globals_):
                fail(where, "G %s: the index is %s, expected %d" % (f[1], f[2], len(globals_)))
            seen[f[1]] = f[4]
            globals_.append((f[1], f[4]))
        elif kind == "I":
            if len(f) not in (5, 6):
                fail(where, "an I row has 5 or 6 fields")
            if f[1] in interfaces:
                fail(where, "I %s twice" % f[1])
            if f[1] not in seen:
                fail(where, "I %s is not a G row before" % f[1])
            if f[4] == "namespace":
                if f[2] != "-" or f[3] != "-":
                    fail(where, "I %s: a namespace has - for its parent and length" % f[1])
                length = 0
            elif f[4] in ("illegal", "new"):
                if not f[3].isdigit():
                    fail(where, "I %s: the length is %r" % (f[1], f[3]))
                length = int(f[3])
            else:
                fail(where, "I %s: the construct is %r" % (f[1], f[4]))
            shares = None
            if len(f) == 6:
                if not f[5].startswith("shares:"):
                    fail(where, "I %s: the sixth field is %r" % (f[1], f[5]))
                shares = f[5][7:]
            interfaces[f[1]] = {"parent": f[2], "length": length, "construct": f[4], "shares": shares,
                                "proto": [], "static": [], "row": number}
        elif kind in ("P", "S"):
            if len(f) != 6:
                fail(where, "a %s row has 6 fields" % kind)
            if f[1] not in interfaces:
                fail(where, "%s %s: no I row before" % (kind, f[1]))
            kinds = PROTOTYPE_KINDS if kind == "P" else STATIC_KINDS
            if f[3] not in kinds:
                fail(where, "%s %s.%s: the kind is %r" % (kind, f[1], f[2], f[3]))
            interfaces[f[1]]["proto" if kind == "P" else "static"].append((f[2], f[3], f[4], f[5], number))
        else:
            fail(where, "unknown row kind %r" % kind)
    return globals_, interfaces


def read_expose(path):
    """Returns (X, M, R, T) of surface-expose.tsv: X and R are {name: fields}, M is {(interface, member): (fields, row)}, T is [(local name, interface, row)]."""
    name = os.path.basename(path)
    x = {}
    m = {}
    r = {}
    t = []
    for number, f in read_rows(path):
        where = "%s:%d" % (name, number)
        kind = f[0]
        if kind == "X":
            if len(f) != 5:
                fail(where, "an X row has 5 fields")
            if f[1] in x:
                fail(where, "X %s twice" % f[1])
            x[f[1]] = (f[2], f[3], f[4], number)
        elif kind == "M":
            if len(f) != 4:
                fail(where, "an M row has 4 fields")
            if (f[1], f[2]) in m:
                fail(where, "M %s.%s twice" % (f[1], f[2]))
            m[(f[1], f[2])] = (f[3], number)
        elif kind == "R":
            if len(f) != 3:
                fail(where, "an R row has 3 fields")
            if f[1] in r:
                fail(where, "R %s twice" % f[1])
            r[f[1]] = (f[2], number)
        elif kind == "T":
            if len(f) != 3:
                fail(where, "a T row has 3 fields")
            if f[1] in [tag[0] for tag in t]:
                fail(where, "T %s twice (rule 11)" % f[1])
            t.append((f[1], f[2], number))
        else:
            fail(where, "unknown row kind %r" % kind)
    return x, m, r, t


def parse_behavior(where, text, writable):
    """Returns (behavior, getter, setter, group) of the text of an M row's last field; behavior 'absent' leaves the member out."""
    if text in ("stub", "absent", "array"):
        return text, None, None, None
    if text.startswith("script:"):
        group = text[7:]
        if GROUP.fullmatch(group) is None:
            fail(where, "the script group %r is not a name of lower case letters, digits and -" % group)
        return "script", None, None, group
    if text.startswith("native:"):
        names = text[7:].split(",")
        if len(names) > 2 or any(IDENT.fullmatch(n) is None for n in names):
            fail(where, "the native function names %r are not one or two C names" % text[7:])
        if len(names) == 2 and not writable:
            fail(where, "a setter is given for a member that is not a writable attribute")
        if len(names) == 1 and writable:
            fail(where, "a writable attribute needs a getter and a setter")
        return "native", names[0], names[1] if len(names) == 2 else None, None
    fail(where, "the behavior is %r (stub, array, native:<getter>[,<setter>], script:<group> or absent)" % text)


def idl_type(where, text):
    """Returns (the enumerator of the type, 1 if the type is nullable) of a type of surface-chrome.tsv, with its typedefs resolved."""
    if text == "-":
        return "SURFACE_IDL_NONE", 0
    nullable = 0
    for _ in range(4):
        if text.endswith("?"):
            nullable = 1
            text = text[:-1]
        if text not in TYPEDEFS:
            break
        text = TYPEDEFS[text]
    return IDL_TYPES.get(text, "SURFACE_IDL_OTHER"), nullable


def c_double(where, text):
    """Returns the C text of a constant's value."""
    if NUMBER.fullmatch(text) is None:
        fail(where, "the constant's value %r is not a finite number" % text)
    return repr(float(text))


def build(bind_dir):
    """Returns the text of surface.inc."""
    chrome_path = os.path.join(bind_dir, "surface-chrome.tsv")
    expose_path = os.path.join(bind_dir, "surface-expose.tsv")
    globals_, interfaces = read_chrome(chrome_path)
    x, m, r, t = read_expose(expose_path)
    binds = read_binds(os.path.join(bind_dir, "internal.h"))
    global_types = dict(globals_)

    # The table's entries, in the observed order of their names: the surface number of an entry is its place here.
    entries = []
    number_of = {}
    for name, _ in globals_:
        row = x.get(name)
        if row is None or row[0] == "absent":
            continue
        number_of[name] = len(entries)
        entries.append(name)
    for name, row in x.items():
        where = "surface-expose.tsv:%d" % row[3]
        if name not in global_types:
            fail(where, "X %s is not a G row" % name)
        if not (row[0] in ("eager", "lazy", "absent") or row[0].startswith("alias:")):
            fail(where, "X %s: the mode is %r" % (name, row[0]))
    for name, (_, row) in r.items():
        if name not in x or x[name][0] == "absent" or x[name][0].startswith("alias:"):
            fail("surface-expose.tsv:%d" % row, "R %s: no X row of an interface" % name)
    for (iface, member), (_, row) in m.items():
        where = "surface-expose.tsv:%d" % row
        if iface not in x or x[iface][0] in ("absent",) or x[iface][0].startswith("alias:"):
            fail(where, "M %s.%s: no X row of an interface" % (iface, member))
        if iface not in interfaces:
            fail(where, "M %s.%s: the interface is not in the observed surface" % (iface, member))
        found = interfaces[iface]["proto"] + interfaces[iface]["static"]
        if member not in [mem[0] for mem in found]:
            fail(where, "M %s.%s: the observed interface has no such member" % (iface, member))

    globals_used = []

    def global_index(where, name):
        if name not in globals_used:
            globals_used.append(name)
        return name

    groups = set()
    natives = set()
    out_interfaces = []
    out_members = []

    # Looks the interfaces up first, so that a parent can be named before the entry that holds it is built.
    def is_table_interface(name):
        return name in number_of and not x[name][0].startswith("alias:")

    for name in entries:
        mode, construct, instances, row = x[name]
        where = "surface-expose.tsv:%d" % row
        entry = {"name": name, "number": number_of[name], "members": [], "group": None}
        out_interfaces.append(entry)
        if mode.startswith("alias:"):
            target = mode[6:]
            if global_types.get(name) != "alias:" + target:
                fail(where, "X %s: the observation says %s is %s, not an alias of %s (rule 6)" % (name, name, global_types.get(name), target))
            if construct != "illegal" or instances != "none":
                fail(where, "X %s: an alias has illegal and none (rule 6)" % name)
            entry["type"] = "SURFACE_ALIAS"
            entry["mode"] = "SURFACE_LAZY"
            if is_table_interface(target):
                entry["parent"] = ("SURFACE_PARENT_SURFACE", str(number_of[target]))
            elif target in GLOBAL_PARENTS:
                entry["parent"] = ("SURFACE_PARENT_GLOBAL", global_index(where, target))
            else:
                fail(where, "X %s: the target %s is neither in the table nor one of the globals %s (rule 6)" % (name, target, ", ".join(GLOBAL_PARENTS)))
            entry.update(construct="SURFACE_CONSTRUCT_ILLEGAL", construct_native="NULL", event_parent="NULL", instances="SURFACE_INSTANCES_NONE",
                         existing=("SURFACE_PARENT_OBJECT", "0"), length=0)
            continue

        iface = interfaces.get(name)
        if iface is None:
            fail(where, "X %s: no I row in the observation" % name)
        if name not in r:
            fail(where, "X %s: no R row" % name)
        namespace = iface["construct"] == "namespace"
        entry["type"] = "SURFACE_NAMESPACE" if namespace else "SURFACE_INTERFACE"
        entry["mode"] = "SURFACE_EAGER" if mode == "eager" else "SURFACE_LAZY"
        entry["length"] = iface["length"]

        # How it is constructed.
        construct_native = "NULL"
        event_parent = "NULL"
        if construct == "illegal":
            construct_enum = "SURFACE_CONSTRUCT_ILLEGAL"
        elif construct.startswith("event:"):
            construct_enum = "SURFACE_CONSTRUCT_EVENT"
            parent_name = construct[6:]
            if IDENT.fullmatch(parent_name) is None:
                fail(where, "X %s: the event's parent init %r is not a name (rule 12)" % (name, parent_name))
            bound = [b for b in binds if b[5:].replace("_", "").lower() == parent_name.lower()]
            if not is_table_interface(parent_name) and not bound:
                fail(where, "X %s: the event's parent init %s is neither in the table nor in internal.h (rule 12)" % (name, parent_name))
            if parent_name != iface["parent"]:
                fail(where, "X %s: the event's parent init %s is not the observed parent %s (rule 12)" % (name, parent_name, iface["parent"]))
            event_parent = '"%s"' % parent_name
        elif construct.startswith("native:"):
            construct_enum = "SURFACE_CONSTRUCT_NATIVE"
            if IDENT.fullmatch(construct[7:]) is None:
                fail(where, "X %s: the constructor %r is not a C name" % (name, construct[7:]))
            construct_native = construct[7:]
            natives.add(construct_native)
        elif construct.startswith("script:"):
            construct_enum = "SURFACE_CONSTRUCT_SCRIPT"
            if GROUP.fullmatch(construct[7:]) is None:
                fail(where, "X %s: the script group %r is not a name" % (name, construct[7:]))
            entry["group"] = construct[7:]
        else:
            fail(where, "X %s: the construct is %r" % (name, construct))
        if namespace and construct != "illegal":
            fail(where, "X %s: a namespace is not constructed" % name)
        if iface["construct"] == "new" and construct == "illegal" and name not in NEW_REFUSED:
            fail(where, "X %s: new works in the observation but the construct is illegal (rule 4)" % name)
        entry["construct"] = construct_enum
        entry["construct_native"] = construct_native
        entry["event_parent"] = event_parent

        # Which objects of it exist.
        existing = ("SURFACE_PARENT_OBJECT", "0")
        if instances == "none":
            instances_enum = "SURFACE_INSTANCES_NONE"
        elif instances == "wrap":
            instances_enum = "SURFACE_INSTANCES_WRAP"
        elif instances.startswith("existing:"):
            instances_enum = "SURFACE_INSTANCES_EXISTING"
            how = instances[9:]
            if how.startswith("bind:"):
                if how[5:] not in binds:
                    fail(where, "X %s: %s is not an interface of internal.h (rule 7)" % (name, how[5:]))
                existing = ("SURFACE_PARENT_BIND", how[5:])
            elif how.startswith("global:"):
                if IDENT.fullmatch(how[7:]) is None or how[7:] not in global_types:
                    fail(where, "X %s: %s is not a global name of the observation (rule 7)" % (name, how[7:]))
                if mode != "eager":
                    fail(where, "X %s: a prototype read from a global is taken at the install, so the interface is eager (rule 7)" % name)
                existing = ("SURFACE_PARENT_GLOBAL", global_index(where, how[7:]))
            else:
                fail(where, "X %s: existing: takes bind:<BIND_X> or global:<name>, not %r" % (name, how))
        else:
            fail(where, "X %s: the instances are %r" % (name, instances))
        if namespace and instances != "none":
            fail(where, "X %s: a namespace has no objects" % name)
        if construct != "illegal" and instances == "none":
            fail(where, "X %s: an interface that is constructed has objects (rule 9)" % name)
        entry["instances"] = instances_enum
        entry["existing"] = existing
        if iface["shares"] is not None and instances_enum != "SURFACE_INSTANCES_EXISTING":
            fail(where, "X %s: a prototype shared with %s is an existing one (rule 7)" % (name, iface["shares"]))

        # Where the parent comes from.
        parent_text, parent_row = r[name]
        where_parent = "surface-expose.tsv:%d" % parent_row
        observed = iface["parent"]
        if parent_text == "object":
            if observed not in ("Object", "-"):
                fail(where_parent, "R %s: object, but the observed parent is %s" % (name, observed))
            entry["parent"] = ("SURFACE_PARENT_OBJECT", "0")
        elif parent_text.startswith("bind:"):
            target = parent_text[5:]
            if target not in binds:
                fail(where_parent, "R %s: %s is not an interface of internal.h (rule 5)" % (name, target))
            if target[5:].replace("_", "").lower() != observed.lower():
                fail(where_parent, "R %s: %s does not name the observed parent %s" % (name, target, observed))
            entry["parent"] = ("SURFACE_PARENT_BIND", target)
        elif parent_text.startswith("surface:"):
            target = parent_text[8:]
            if not is_table_interface(target):
                fail(where_parent, "R %s: surface:%s is not an interface of the table (rule 5)" % (name, target))
            if target != observed:
                fail(where_parent, "R %s: %s, but the observed parent is %s" % (name, target, observed))
            entry["parent"] = ("SURFACE_PARENT_SURFACE", str(number_of[target]))
        elif parent_text.startswith("global:"):
            target = parent_text[7:]
            if target not in GLOBAL_PARENTS:
                fail(where_parent, "R %s: global:%s is not one of %s (rule 5)" % (name, target, ", ".join(GLOBAL_PARENTS)))
            if target != observed:
                fail(where_parent, "R %s: %s, but the observed parent is %s" % (name, target, observed))
            entry["parent"] = ("SURFACE_PARENT_GLOBAL", global_index(where_parent, target))
        else:
            fail(where_parent, "R %s: the parent is %r" % (name, parent_text))

        # The members, in the observed order: the prototype's, then the interface object's.  The constructor row is not a member.
        members = []
        for member, kind, value, idl_type_text, member_row in iface["proto"]:
            if member != "constructor" and not namespace:
                members.append((member, kind, value, idl_type_text, member_row, False))
        for member, kind, value, idl_type_text, member_row in iface["static"]:
            members.append((member, kind, value, idl_type_text, member_row, True))
        for member, kind, value, idl_type_text, member_row, static in members:
            where_member = "%s.%s (surface-chrome.tsv:%d)" % (name, member, member_row)
            symbol = "SURFACE_SYMBOL_NONE"
            if member.startswith("@@"):
                if member[2:] not in SYMBOLS:
                    fail(where_member, "the symbol %s is not one of %s (rule 10)" % (member, ", ".join("@@" + s for s in SYMBOLS)))
                symbol = SYMBOLS[member[2:]]
            elif re.fullmatch(r"[A-Za-z_$][A-Za-z0-9_$]*", member) is None:
                fail(where_member, "the member name is odd")
            decided = m.get((name, member))
            is_constant = kind == "const"
            forward = PUT_FORWARDS.get((name, member))
            if forward is not None and kind != "attr-rw":
                fail(where_member, "a member that forwards its setter is an attribute with a setter in the observation")
            writable = kind == "attr-rw" and forward is None
            if decided is not None:
                behavior, getter, setter, group = parse_behavior("surface-expose.tsv:%d: M %s.%s" % (decided[1], name, member), decided[0], writable)
            else:
                behavior, getter, setter, group = ("stub", None, None, None)
                if is_constant:
                    behavior = "constant"
            if behavior == "absent":
                continue
            if is_constant:
                if behavior != "constant":
                    fail(where_member, "a constant has no behavior to give (use absent to leave it out)")
                behavior_enum = "SURFACE_NATIVE"
            elif behavior == "array":
                if static or kind != "op" or member not in ARRAY_OPERATIONS:
                    fail(where_member, "array is for the operations %s" % ", ".join(ARRAY_OPERATIONS))
                if not any(mem[0] == "length" and mem[1] != "op" for mem in iface["proto"]):
                    fail(where_member, "array is for an interface with a length attribute (a value iterable)")
                behavior_enum = "SURFACE_ARRAY"
            elif behavior == "stub":
                if static:
                    fail(where_member, "a static member is not a stub (rule 3)")
                if namespace:
                    fail(where_member, "a member of a namespace is not a stub (rule 9)")
                if instances_enum == "SURFACE_INSTANCES_WRAP":
                    fail(where_member, "a member of an interface whose objects exist is not a stub (rule 2)")
                if instances_enum == "SURFACE_INSTANCES_EXISTING":
                    fail(where_member, "a member of an interface of existing objects is not a stub (rule 7)")
                if construct != "illegal":
                    fail(where_member, "a member of an interface that is constructed is not a stub (rule 9)")
                behavior_enum = "SURFACE_STUB"
            elif behavior == "native":
                behavior_enum = "SURFACE_NATIVE"
                natives.add(getter)
                if setter is not None:
                    natives.add(setter)
            else:
                behavior_enum = "SURFACE_SCRIPT"
            if is_constant:
                length = 0
                constant = c_double(where_member, value)
            else:
                length = int(value) if kind in ("op", "sop") else 0
                constant = "0.0"
            kind_enum = STATIC_KINDS[kind] if static else PROTOTYPE_KINDS[kind]
            if forward is not None:
                kind_enum = "SURFACE_ATTRIBUTE_FORWARD"
            idl, nullable = idl_type(where_member, idl_type_text)
            entry["members"].append((member, kind_enum, behavior_enum, symbol, idl, nullable,
                                     group if behavior_enum == "SURFACE_SCRIPT" else None, length, constant,
                                     c_string(forward) if forward is not None else "NULL", getter or "NULL", setter or "NULL"))

        # An interface no script constructs has the group its members use, when they use only one.
        member_groups = {m[6] for m in entry["members"] if m[6] is not None}
        if entry["group"] is None and len(member_groups) == 1:
            entry["group"] = member_groups.pop()

    # A loop of parents, and an eager interface whose parent is made later.
    for entry in out_interfaces:
        if entry["type"] == "SURFACE_ALIAS":
            continue
        chain = [entry["name"]]
        current = entry
        while current["parent"][0] == "SURFACE_PARENT_SURFACE":
            parent = out_interfaces[int(current["parent"][1])]
            if parent["name"] in chain:
                fail("surface-expose.tsv", "the parents of %s form a loop (rule 8)" % entry["name"])
            chain.append(parent["name"])
            if entry["mode"] == "SURFACE_EAGER" and parent["mode"] != "SURFACE_EAGER":
                fail("surface-expose.tsv", "%s is eager but its ancestor %s is not (rule 8)" % (entry["name"], parent["name"]))
            current = parent

    # An event of the table is built on the binding's Event or UIEvent and holds no more values than an event has, of types it handles (rule 12).
    for entry in out_interfaces:
        constructed = entry.get("construct") == "SURFACE_CONSTRUCT_EVENT"
        if not constructed and not any(member[9] == "bind_surface_event_get" for member in entry["members"]):
            continue
        current = entry
        attributes = [member for member in current["members"] if member[1] in ("SURFACE_ATTRIBUTE", "SURFACE_ATTRIBUTE_WRITABLE")]
        while current["parent"][0] == "SURFACE_PARENT_SURFACE":
            current = out_interfaces[int(current["parent"][1])]
            attributes += [member for member in current["members"] if member[1] in ("SURFACE_ATTRIBUTE", "SURFACE_ATTRIBUTE_WRITABLE")]
        if constructed and (current["parent"][0] != "SURFACE_PARENT_BIND" or current["parent"][1] not in EVENT_ROOTS):
            fail("surface-expose.tsv", "%s is constructed as an event but its parents do not lead to %s (rule 12)" % (entry["name"], " or ".join(EVENT_ROOTS)))
        if len(attributes) > EVENT_SLOTS:
            fail("surface-expose.tsv", "%s has %d attributes with its parents, more than an event holds (rule 12)" % (entry["name"], len(attributes)))
        for member in attributes:
            idl, nullable = member[4], member[5]
            if idl not in EVENT_TYPES and not (idl in EVENT_NULLABLE_TYPES and nullable):
                fail("surface-expose.tsv", "%s.%s has a type an event does not handle (rule 12)" % (entry["name"], member[0]))
            if idl == "SURFACE_IDL_DOUBLE" and (entry["name"], member[0]) not in EVENT_REQUIRED_DOUBLES:
                fail("surface-expose.tsv", "%s.%s is a double that is not listed as required (rule 12)" % (entry["name"], member[0]))

    # The numbers a function keeps (rule 13).
    if len(out_interfaces) > INTERFACE_LIMIT or any(len(entry["members"]) > MEMBER_LIMIT for entry in out_interfaces):
        fail("surface-expose.tsv", "too many interfaces or members for the data of a function (rule 13)")

    # The SVG elements' local names: each is of an interface whose objects exist and whose parents lead to an SVG interface of the binding (rule 11).
    tags = []
    for local, iface, row in t:
        where = "surface-expose.tsv:%d" % row
        if IDENT.fullmatch(local) is None:
            fail(where, "T %s: the local name is odd (rule 11)" % local)
        if not is_table_interface(iface) or x[iface][2] != "wrap" or interfaces.get(iface, {}).get("construct") == "namespace":
            fail(where, "T %s: %s is not an interface of the table whose objects exist (rule 11)" % (local, iface))
        current = out_interfaces[number_of[iface]]
        while current["parent"][0] == "SURFACE_PARENT_SURFACE":
            current = out_interfaces[int(current["parent"][1])]
        if current["parent"][0] != "SURFACE_PARENT_BIND" or not current["parent"][1].startswith("BIND_SVG_"):
            fail(where, "T %s: the parents of %s do not lead to an SVG interface of internal.h (rule 11)" % (local, iface))
        tags.append((local, number_of[iface]))

    # The scripts of the groups: a group's source does not name the global object (the page may have changed it).
    group_names = sorted({e["group"] for e in out_interfaces if e["group"] is not None} |
                         {m[6] for e in out_interfaces for m in e["members"] if m[6] is not None})
    for group in group_names:
        source = os.path.join(bind_dir, "surface-js", group + ".js")
        try:
            with open(source, "rb") as stream:
                text = stream.read().decode("utf-8")
        except (OSError, UnicodeDecodeError) as error:
            fail("surface-js/%s.js" % group, "cannot read: %s" % error)
        word = re.search(r"\b(globalThis|window|self)\b", text)
        if word is not None:
            fail("surface-js/%s.js" % group, "the source names %s, which the page may have changed" % word.group(1))
    for entry in out_interfaces:
        entry["group_number"] = group_names.index(entry["group"]) + 1 if entry["group"] is not None else 0

    return write_inc(out_interfaces, globals_, number_of, globals_used, group_names, sorted(natives), tags)


def c_string(text):
    return '"%s"' % text.replace("\\", "\\\\").replace('"', '\\"')


def write_inc(interfaces, globals_, number_of, globals_used, group_names, natives, tags):
    """Returns the text of surface.inc."""
    global_list = sorted(globals_used)
    global_number = {name: index for index, name in enumerate(global_list)}
    out = ["/* Made by tools/gen-surface.py from bind/surface-chrome.tsv and bind/surface-expose.tsv; edit those and run the script. */\n"]

    # The native functions the table names.
    if natives:
        out.append("\n/* The functions the table's members and constructors call. */\n")
    for name in natives:
        out.append("int %s(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);\n" % name)

    # The globals.
    out.append("\n/* The globals of the prelude the table's parents, aliases and existing prototypes name, by the index the table gives. */\n")
    out.append("#define SURFACE_GLOBAL_COUNT %d\n" % len(global_list))
    out.append("static const char *const surface_globals[] = {\n")
    for name in global_list:
        out.append("\t%s,\n" % c_string(name))
    if not global_list:
        out.append("\tNULL\n")
    out.append("};\n")

    # The script groups.
    out.append("\n/* The names of the script groups (bind/surface-js/<name>.js) by group number; number 0 is no group. */\n")
    out.append("#define SURFACE_GROUP_COUNT %d\n" % len(group_names))
    out.append("static const char *const surface_group_names[] = {\n\tNULL,\n")
    for name in group_names:
        out.append("\t%s,\n" % c_string(name))
    out.append("};\n")

    # The members, interface by interface.
    first = []
    total = 0
    for entry in interfaces:
        first.append(total)
        total += len(entry["members"])
    out.append("\n")
    out.append(SOURCE_COMMENT)
    out.append("#define SURFACE_MEMBER_COUNT %d\n" % total)
    out.append("static const struct surface_member surface_members[] = {\n")
    if total == 0:
        out.append("\t{ NULL, SURFACE_ATTRIBUTE, SURFACE_STUB, SURFACE_SYMBOL_NONE, SURFACE_IDL_NONE, 0, 0, 0, 0.0, NULL, NULL, NULL }\n")
    for entry in interfaces:
        if not entry["members"]:
            continue
        out.append("\t/* %s */\n" % entry["name"])
        for member, kind, behavior, symbol, idl, nullable, group, length, constant, forward, getter, setter in entry["members"]:
            number = group_names.index(group) + 1 if group is not None else 0
            out.append("\t{ %s, %s, %s, %s, %s, %d, %d, %d, %s, %s, %s, %s },\n" % (c_string(member), kind, behavior, symbol, idl, nullable,
                                                                                    number, length, constant, forward, getter, setter))
    out.append("};\n")

    # The interfaces, by surface number.
    out.append("\n/* The interfaces, namespaces and aliases the table holds, by surface number (the observed order of their names). */\n")
    out.append("#define SURFACE_INTERFACE_COUNT %d\n" % len(interfaces))
    out.append("static const struct surface_interface surface_interfaces[] = {\n")
    if not interfaces:
        out.append("\t{ NULL, SURFACE_INTERFACE, SURFACE_LAZY, SURFACE_CONSTRUCT_ILLEGAL, SURFACE_INSTANCES_NONE, SURFACE_PARENT_OBJECT, 0, "
                   "SURFACE_PARENT_OBJECT, 0, 0, 0, NULL, NULL, 0, 0 }\n")
    for index, entry in enumerate(interfaces):
        parent_kind, parent = entry["parent"]
        existing_kind, existing = entry["existing"]
        if parent_kind == "SURFACE_PARENT_GLOBAL":
            parent = str(global_number[parent])
        if existing_kind == "SURFACE_PARENT_GLOBAL":
            existing = str(global_number[existing])
        out.append("\t{ %s, %s, %s, %s, %s, %s, %d, %s, %s, %s, %d, %s, %s, %d, %d }, /* %d */\n" % (
            c_string(entry["name"]), entry["type"], entry["mode"], entry["construct"], entry["instances"], parent_kind, entry["group_number"],
            existing_kind, parent, existing, entry["length"], entry["construct_native"], entry["event_parent"], first[index],
            len(entry["members"]), index))
    out.append("};\n")

    # The SVG elements' local names and the interfaces of their objects.
    out.append("\n/* The local names of the SVG elements whose objects have an interface of the table, with its surface number. */\n")
    out.append("#define SURFACE_SVG_TAG_COUNT %d\n" % len(tags))
    out.append("static const struct surface_svg_tag surface_svg_tags[] = {\n")
    for local, number in tags:
        out.append("\t{ %s, %d },\n" % (c_string(local), number))
    if not tags:
        out.append("\t{ NULL, 0 }\n")
    out.append("};\n")

    # The order of the global names.
    out.append("\n")
    out.append(SOURCE_COMMENT)
    out.append("#define SURFACE_ORDER_COUNT %d\n" % len(globals_))
    out.append("static const struct surface_order surface_order[] = {\n")
    for name, _ in globals_:
        out.append("\t{ %s, %d },\n" % (c_string(name), number_of.get(name, -1)))
    out.append("};\n")
    return "".join(out)


def main(argv):
    check = False
    bind_dir = os.path.join(LIBBROWSER, "bind")
    args = argv[1:]
    while args:
        arg = args.pop(0)
        if arg == "--check":
            check = True
        elif arg == "--bind" and args:
            bind_dir = os.path.abspath(args.pop(0))
        else:
            sys.stderr.write("usage: gen-surface.py [--check] [--bind DIR]\n")
            return 2
    try:
        content = build(bind_dir)
    except InputError as error:
        sys.stderr.write("gen-surface: %s\n" % error)
        return 2

    path = os.path.join(bind_dir, "surface.inc")
    try:
        with open(path, "rb") as stream:
            current = stream.read().decode("utf-8")
    except (OSError, UnicodeDecodeError):
        current = None
    if check:
        if current != content:
            print("gen-surface: %s differs" % os.path.relpath(path, LIBBROWSER))
            return 1
        print("gen-surface: OK")
        return 0
    if current == content:
        print("gen-surface: up to date")
        return 0
    with open(path, "w", encoding="utf-8", newline="") as stream:
        stream.write(content)
    print("gen-surface: wrote %s" % os.path.relpath(path, LIBBROWSER))
    source = os.path.join(bind_dir, "surface.c")
    if os.path.exists(source):
        os.utime(source)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
