#!/usr/bin/env python3
"""Host test of userland/desktop/libbrowser/tools/gen-surface.py.

 python3 tests/browser-surface-gen-host-test.py [WORKDIR]

The tool must write the lines of a small table that were worked out by hand here, refuse (exit 2, with the
rule it names) each input that breaks a rule of the table, accept the same input with the break removed,
and write the committed bind/surface.inc again byte for byte.  The last line is
`browser-surface-gen-host-test: PASS` or FAIL.

zedBSD
Copyright (C) 2026 Awe Morris
SPDX-License-Identifier: Zlib
"""
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LIBBROWSER = os.path.join(ROOT, "userland", "desktop", "libbrowser")
TOOL = os.path.join(LIBBROWSER, "tools", "gen-surface.py")
BIND = os.path.join(LIBBROWSER, "bind")
WORK = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "build", "tmp", "browser-surface-gen"))

failures = 0
checks = 0


def check(ok, what):
	"""Records one check."""
	global failures, checks
	checks += 1
	if not ok:
		failures += 1
		print("FAIL: " + what)


def tsv(text):
	"""Returns the rows of text, whose fields are separated by spaces of two or more, as tab separated rows."""
	rows = []
	for line in text.strip("\n").split("\n"):
		line = line.strip()
		if line == "":
			continue
		rows.append("\t".join(f.strip() for f in line.split("  ") if f.strip() != ""))
	return "\n".join(rows) + "\n"


INTERNAL = "enum bind_interface_index {\n\tBIND_EVENT_TARGET,\n\tBIND_PERFORMANCE_ENTRY,\n\tBIND_SVG_ELEMENT,\n\tBIND_INTERFACES\n};\n"

# A small observation: a parent (Plain) with a stub-able prototype, its child, a constructible interface with
# a static operation and constant, a namespace, an alias, children of a global and of a bind interface, and two
# SVG elements (one the child of the other, the first a child of a bind interface).
CHROME = tsv("""
G  Object  0  cw  iface
G  Plain  1  cw  iface
G  Kid  2  cw  iface
G  Maker  3  cw  iface
G  Tools  4  cw  obj
G  PlainAlias  5  cw  alias:Plain
G  Animation  6  cw  iface
G  PerformanceEntry  7  cw  iface
G  Slide  8  cw  iface
G  Entry  9  cw  iface
G  CSSMarginRule  10  cw  iface
G  crypto  11  ec  getter
G  SVGElement  12  cw  iface
G  Dot  13  cw  iface
G  BigDot  14  cw  iface
I  Plain  Object  0  illegal
P  Plain  constructor  op  0  -
P  Plain  size  attr  -  long
P  Plain  name  attr-rw  -  DOMString
P  Plain  go  op  2  -
P  Plain  @@iterator  op  0  -
P  Plain  LIMIT  const  7  -
P  Plain  when  attr  -  DOMHighResTimeStamp?
P  Plain  onx  attr-rw  -  EventHandler
P  Plain  amount  attr  -  Millisecond
P  Plain  other  attr  -  XRSpace?
I  Kid  Plain  0  illegal
P  Kid  constructor  op  0  -
P  Kid  extra  attr  -  boolean
I  Maker  Object  1  new
P  Maker  constructor  op  1  -
P  Maker  value  attr  -  double
S  Maker  from  sop  1  -
S  Maker  ZERO  const  0  -
I  Tools  -  -  namespace
S  Tools  make  sop  0  -
I  Slide  Animation  0  illegal
P  Slide  constructor  op  0  -
I  Entry  PerformanceEntry  0  illegal
P  Entry  constructor  op  0  -
I  CSSMarginRule  Object  0  illegal
P  CSSMarginRule  constructor  op  0  -
P  CSSMarginRule  style  attr-rw  -  CSSStyleDeclaration
I  Dot  SVGElement  0  illegal
P  Dot  constructor  op  0  -
I  BigDot  Dot  0  illegal
P  BigDot  constructor  op  0  -
""")

EXPOSE = tsv("""
X  Plain  lazy  illegal  none
R  Plain  object
X  Kid  lazy  illegal  none
R  Kid  surface:Plain
X  Maker  lazy  native:make_maker  wrap
R  Maker  object
M  Maker  value  native:maker_value
M  Maker  from  native:maker_from
X  Tools  lazy  illegal  none
R  Tools  object
M  Tools  make  native:tools_make
X  PlainAlias  alias:Plain  illegal  none
X  Slide  lazy  illegal  none
R  Slide  global:Animation
X  Entry  lazy  illegal  none
R  Entry  bind:BIND_PERFORMANCE_ENTRY
X  CSSMarginRule  lazy  illegal  none
R  CSSMarginRule  object
X  Dot  lazy  illegal  wrap
R  Dot  bind:BIND_SVG_ELEMENT
X  BigDot  lazy  illegal  wrap
R  BigDot  surface:Dot
T  dot  Dot
T  bigdot  BigDot
""")


def run(chrome, expose, internal=INTERNAL, files=None, extra=None):
	"""Runs the tool with a bind/ made of the arguments; returns (exit status, standard error, surface.inc or None)."""
	directory = os.path.join(WORK, "case")
	shutil.rmtree(directory, ignore_errors=True)
	os.makedirs(directory)
	for name, text in (("surface-chrome.tsv", chrome), ("surface-expose.tsv", expose), ("internal.h", internal)):
		with open(os.path.join(directory, name), "w", encoding="utf-8", newline="") as stream:
			stream.write(text)
	for name, text in (files or {}).items():
		os.makedirs(os.path.dirname(os.path.join(directory, name)), exist_ok=True)
		with open(os.path.join(directory, name), "w", encoding="utf-8", newline="") as stream:
			stream.write(text)
	process = subprocess.run(["/usr/bin/python3", "-I", TOOL, "--bind", directory] + (extra or []), capture_output=True, text=True, timeout=60)
	inc = None
	path = os.path.join(directory, "surface.inc")
	if os.path.exists(path):
		with open(path, encoding="utf-8") as stream:
			inc = stream.read()
	return process.returncode, process.stderr, inc


def refuses(what, chrome, expose, rule, **kw):
	"""Checks that the tool exits 2 and names rule in its message."""
	status, error, _ = run(chrome, expose, **kw)
	check(status == 2, "%s: exit status %d, expected 2" % (what, status))
	check(rule in error, "%s: the message %r does not name %r" % (what, error.strip(), rule))


def accepts(what, chrome, expose, **kw):
	"""Checks that the tool exits 0; returns surface.inc."""
	status, error, inc = run(chrome, expose, **kw)
	check(status == 0 and inc is not None, "%s: exit status %d (%s)" % (what, status, error.strip()))
	return inc or ""


def main():
	shutil.rmtree(WORK, ignore_errors=True)
	os.makedirs(WORK)

	# The lines of the small table, worked out by hand: surface numbers follow the observed order (Plain 0, Kid 1,
	# Maker 2, Tools 3, PlainAlias 4, Slide 5, Entry 6); Plain's members come first (5), then Kid's (1), Maker's (3), Tools' (1).
	inc = accepts("the small table", CHROME, EXPOSE)
	for line in (
		'\t{ "size", SURFACE_ATTRIBUTE, SURFACE_STUB, SURFACE_SYMBOL_NONE, SURFACE_IDL_LONG, 0, 0, 0, 0.0, NULL, NULL, NULL },',
		'\t{ "name", SURFACE_ATTRIBUTE_WRITABLE, SURFACE_STUB, SURFACE_SYMBOL_NONE, SURFACE_IDL_DOMSTRING, 0, 0, 0, 0.0, NULL, NULL, NULL },',
		'\t{ "go", SURFACE_OPERATION, SURFACE_STUB, SURFACE_SYMBOL_NONE, SURFACE_IDL_NONE, 0, 0, 2, 0.0, NULL, NULL, NULL },',
		'\t{ "@@iterator", SURFACE_OPERATION, SURFACE_STUB, SURFACE_SYMBOL_ITERATOR, SURFACE_IDL_NONE, 0, 0, 0, 0.0, NULL, NULL, NULL },',
		'\t{ "when", SURFACE_ATTRIBUTE, SURFACE_STUB, SURFACE_SYMBOL_NONE, SURFACE_IDL_DOUBLE, 1, 0, 0, 0.0, NULL, NULL, NULL },',
		'\t{ "onx", SURFACE_ATTRIBUTE_WRITABLE, SURFACE_STUB, SURFACE_SYMBOL_NONE, SURFACE_IDL_EVENT_HANDLER, 1, 0, 0, 0.0, NULL, NULL, NULL },',
		'\t{ "amount", SURFACE_ATTRIBUTE, SURFACE_STUB, SURFACE_SYMBOL_NONE, SURFACE_IDL_UNSIGNED_LONG_LONG, 0, 0, 0, 0.0, NULL, NULL, NULL },',
		'\t{ "other", SURFACE_ATTRIBUTE, SURFACE_STUB, SURFACE_SYMBOL_NONE, SURFACE_IDL_OTHER, 1, 0, 0, 0.0, NULL, NULL, NULL },',
		'\t{ "style", SURFACE_ATTRIBUTE_FORWARD, SURFACE_STUB, SURFACE_SYMBOL_NONE, SURFACE_IDL_OTHER, 0, 0, 0, 0.0, "cssText", NULL, NULL },',
		'\t{ "LIMIT", SURFACE_CONSTANT, SURFACE_NATIVE, SURFACE_SYMBOL_NONE, SURFACE_IDL_NONE, 0, 0, 0, 7.0, NULL, NULL, NULL },',
		'\t{ "value", SURFACE_ATTRIBUTE, SURFACE_NATIVE, SURFACE_SYMBOL_NONE, SURFACE_IDL_DOUBLE, 0, 0, 0, 0.0, NULL, maker_value, NULL },',
		'\t{ "from", SURFACE_STATIC_OPERATION, SURFACE_NATIVE, SURFACE_SYMBOL_NONE, SURFACE_IDL_NONE, 0, 0, 1, 0.0, NULL, maker_from, NULL },',
		'\t{ "ZERO", SURFACE_STATIC_CONSTANT, SURFACE_NATIVE, SURFACE_SYMBOL_NONE, SURFACE_IDL_NONE, 0, 0, 0, 0.0, NULL, NULL, NULL },',
		'\t{ "make", SURFACE_STATIC_OPERATION, SURFACE_NATIVE, SURFACE_SYMBOL_NONE, SURFACE_IDL_NONE, 0, 0, 0, 0.0, NULL, tools_make, NULL },',
		'\t{ "Plain", SURFACE_INTERFACE, SURFACE_LAZY, SURFACE_CONSTRUCT_ILLEGAL, SURFACE_INSTANCES_NONE, SURFACE_PARENT_OBJECT, 0, '
		'SURFACE_PARENT_OBJECT, 0, 0, 0, NULL, NULL, 0, 9 }, /* 0 */',
		'\t{ "Kid", SURFACE_INTERFACE, SURFACE_LAZY, SURFACE_CONSTRUCT_ILLEGAL, SURFACE_INSTANCES_NONE, SURFACE_PARENT_SURFACE, 0, '
		'SURFACE_PARENT_OBJECT, 0, 0, 0, NULL, NULL, 9, 1 }, /* 1 */',
		'\t{ "Maker", SURFACE_INTERFACE, SURFACE_LAZY, SURFACE_CONSTRUCT_NATIVE, SURFACE_INSTANCES_WRAP, SURFACE_PARENT_OBJECT, 0, '
		'SURFACE_PARENT_OBJECT, 0, 0, 1, make_maker, NULL, 10, 3 }, /* 2 */',
		'\t{ "Tools", SURFACE_NAMESPACE, SURFACE_LAZY, SURFACE_CONSTRUCT_ILLEGAL, SURFACE_INSTANCES_NONE, SURFACE_PARENT_OBJECT, 0, '
		'SURFACE_PARENT_OBJECT, 0, 0, 0, NULL, NULL, 13, 1 }, /* 3 */',
		'\t{ "PlainAlias", SURFACE_ALIAS, SURFACE_LAZY, SURFACE_CONSTRUCT_ILLEGAL, SURFACE_INSTANCES_NONE, SURFACE_PARENT_SURFACE, 0, '
		'SURFACE_PARENT_OBJECT, 0, 0, 0, NULL, NULL, 14, 0 }, /* 4 */',
		'\t{ "Slide", SURFACE_INTERFACE, SURFACE_LAZY, SURFACE_CONSTRUCT_ILLEGAL, SURFACE_INSTANCES_NONE, SURFACE_PARENT_GLOBAL, 0, '
		'SURFACE_PARENT_OBJECT, 0, 0, 0, NULL, NULL, 14, 0 }, /* 5 */',
		'\t{ "Entry", SURFACE_INTERFACE, SURFACE_LAZY, SURFACE_CONSTRUCT_ILLEGAL, SURFACE_INSTANCES_NONE, SURFACE_PARENT_BIND, 0, '
		'SURFACE_PARENT_OBJECT, BIND_PERFORMANCE_ENTRY, 0, 0, NULL, NULL, 14, 0 }, /* 6 */',
		'\t{ "Dot", SURFACE_INTERFACE, SURFACE_LAZY, SURFACE_CONSTRUCT_ILLEGAL, SURFACE_INSTANCES_WRAP, SURFACE_PARENT_BIND, 0, '
		'SURFACE_PARENT_OBJECT, BIND_SVG_ELEMENT, 0, 0, NULL, NULL, 15, 0 }, /* 8 */',
		'\t{ "BigDot", SURFACE_INTERFACE, SURFACE_LAZY, SURFACE_CONSTRUCT_ILLEGAL, SURFACE_INSTANCES_WRAP, SURFACE_PARENT_SURFACE, 0, '
		'SURFACE_PARENT_OBJECT, 8, 0, 0, NULL, NULL, 15, 0 }, /* 9 */',
		'\t{ "dot", 8 },', '\t{ "bigdot", 9 },', "#define SURFACE_SVG_TAG_COUNT 2",
		'\t{ "Object", -1 },', '\t{ "Plain", 0 },', '\t{ "Tools", 3 },', '\t{ "PlainAlias", 4 },', '\t{ "Animation", -1 },',
		'\t{ "Entry", 6 },', '\t{ "CSSMarginRule", 7 },', '\t{ "crypto", -1 },', '\t{ "SVGElement", -1 },', '\t{ "Dot", 8 },',
		'\t{ "BigDot", 9 },',
		'\t"Animation",',
		"int maker_value(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);",
		"int make_maker(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);",
		"#define SURFACE_MEMBER_COUNT 15", "#define SURFACE_INTERFACE_COUNT 10", "#define SURFACE_ORDER_COUNT 15",
		"#define SURFACE_GLOBAL_COUNT 1", "#define SURFACE_GROUP_COUNT 0",
	):
		check(line in inc.split("\n") or line in inc, "the small table lacks: " + line)
	# The Chrome order of the names is the table's order, and the same input writes the same file.
	order = [l for l in inc.split("surface_order[] = {")[1].split("\n") if l.startswith('\t{ "') and l.endswith(" },") and "SURFACE" not in l]
	check([l.split('"')[1] for l in order] == ["Object", "Plain", "Kid", "Maker", "Tools", "PlainAlias", "Animation", "PerformanceEntry",
	      "Slide", "Entry", "CSSMarginRule", "crypto", "SVGElement", "Dot", "BigDot"], "surface_order is not in the observed order")
	status, _, again = run(CHROME, EXPOSE)
	check(status == 0 and again == inc, "the same input did not write the same file")
	status, _, _ = run(CHROME, EXPOSE, extra=["--check"])
	check(status == 1, "--check of a bind/ with no surface.inc exits %d, expected 1" % status)

	# Rule 1-3: where a stub may be.
	refuses("rule 2: objects exist and a member has no M row", CHROME, EXPOSE.replace("M\tMaker\tvalue\tnative:maker_value\n", ""), "rule 2")
	refuses("rule 2: objects exist and a member is a stub", CHROME, EXPOSE.replace("native:maker_value", "stub"), "rule 2")
	refuses("rule 3: a static member is a stub", CHROME, EXPOSE.replace("native:maker_from", "stub"), "rule 3")
	refuses("rule 3: a static member has no M row", CHROME, EXPOSE.replace("M\tMaker\tfrom\tnative:maker_from\n", ""), "rule 3")
	accepts("rule 3: a static member that is absent", CHROME, EXPOSE.replace("native:maker_from", "absent"))
	# Rule 4: constructible in the observation.
	refuses("rule 4: new is illegal", CHROME, EXPOSE.replace("native:make_maker", "illegal"), "rule 4")
	# Rule 5: parents.
	refuses("rule 5: a surface parent that the table does not hold", CHROME, EXPOSE.replace("surface:Plain", "surface:Nothing"), "rule 5")
	refuses("rule 5: a bind parent that is not in internal.h", CHROME, EXPOSE.replace("BIND_PERFORMANCE_ENTRY", "BIND_NOTHING"), "rule 5")
	refuses("rule 5: a global parent that is not allowed", CHROME.replace("Slide\tAnimation", "Slide\tOther"), EXPOSE.replace("global:Animation", "global:Other"), "rule 5")
	refuses("rule 5: an alias parent", CHROME, EXPOSE.replace("surface:Plain", "surface:PlainAlias"), "rule 5")
	# Rule 6: alias.
	refuses("rule 6: an alias of a name that is not held", CHROME.replace("alias:Plain", "alias:Nothing"), EXPOSE.replace("alias:Plain", "alias:Nothing"), "rule 6")
	accepts("rule 6: an alias of an allowed global", CHROME.replace("alias:Plain", "alias:Animation"), EXPOSE.replace("alias:Plain", "alias:Animation"))
	# Rule 7: existing objects.
	existing = EXPOSE.replace("X\tPlain\tlazy\tillegal\tnone", "X\tPlain\tlazy\tillegal\texisting:bind:BIND_EVENT_TARGET")
	refuses("rule 7: existing objects and a stub", CHROME, existing, "rule 7")
	existing_all = existing + "".join("M\tPlain\t%s\tnative:plain_%s\n" % (m, i) for i, m in enumerate(("size", "go", "@@iterator")))
	existing_all += "M\tPlain\tname\tnative:plain_name,plain_set_name\nM\tPlain\tonx\tnative:plain_onx,plain_set_onx\n"
	existing_all += "M\tPlain\twhen\tnative:plain_when\nM\tPlain\tamount\tnative:plain_amount\nM\tPlain\tother\tnative:plain_other\n"
	inc = accepts("rule 7: existing objects with native members", CHROME, existing_all)
	check('SURFACE_INSTANCES_EXISTING, SURFACE_PARENT_OBJECT, 0, SURFACE_PARENT_BIND, 0, BIND_EVENT_TARGET' in inc,
	      "an existing prototype is not written as the bind interface")
	refuses("rule 7: an existing prototype of an unknown bind interface", CHROME, existing_all.replace("BIND_EVENT_TARGET", "BIND_NOTHING"), "rule 7")
	refuses("rule 7: a prototype read from a global is taken at the install", CHROME,
	        existing_all.replace("existing:bind:BIND_EVENT_TARGET", "existing:global:crypto"), "rule 7")
	accepts("rule 7: eager with a prototype read from a global", CHROME,
	        existing_all.replace("existing:bind:BIND_EVENT_TARGET", "existing:global:crypto").replace("X\tPlain\tlazy", "X\tPlain\teager"))
	# Rule 8: parents.
	eager_kid = EXPOSE.replace("X\tKid\tlazy", "X\tKid\teager")
	refuses("rule 8: an eager interface with a lazy parent", CHROME, eager_kid, "rule 8")
	accepts("rule 8: an eager interface with an eager parent", CHROME, eager_kid.replace("X\tPlain\tlazy", "X\tPlain\teager"))
	loop_chrome = CHROME.replace("I\tPlain\tObject", "I\tPlain\tKid")
	refuses("rule 8: parents that form a loop", loop_chrome, EXPOSE.replace("R\tPlain\tobject", "R\tPlain\tsurface:Kid"), "rule 8")
	# Rule 9: constructed interfaces and namespaces.
	refuses("rule 9: constructed with no objects", CHROME, EXPOSE.replace("native:make_maker\twrap", "native:make_maker\tnone"), "rule 9")
	refuses("rule 9: a namespace member is a stub", CHROME, EXPOSE.replace("M\tTools\tmake\tnative:tools_make\n", ""), "rule 3")
	# Rule 10: symbols.
	refuses("rule 10: Symbol.toStringTag", CHROME.replace("@@iterator", "@@toStringTag"), EXPOSE, "rule 10")
	refuses("rule 10: an unknown symbol", CHROME.replace("@@iterator", "@@nothing"), EXPOSE, "rule 10")
	# Rule 11: the SVG elements' local names.
	refuses("rule 11: a local name of an interface with no objects", CHROME, EXPOSE + "T\tplain\tPlain\n", "rule 11")
	refuses("rule 11: a local name of an interface that is not held", CHROME, EXPOSE + "T\tnothing\tNothing\n", "rule 11")
	refuses("rule 11: a local name of an interface that is no SVG element's", CHROME.replace("I\tDot\tSVGElement", "I\tDot\tPerformanceEntry"),
	        EXPOSE.replace("R\tDot\tbind:BIND_SVG_ELEMENT", "R\tDot\tbind:BIND_PERFORMANCE_ENTRY"), "rule 11")
	refuses("rule 11: a local name twice", CHROME, EXPOSE + "T\tdot\tBigDot\n", "twice")
	refuses("rule 11: a T row of the wrong size", CHROME, EXPOSE + "T\tdot\n", "3 fields")
	inc = accepts("rule 11: no local names", CHROME, EXPOSE.replace("T\tdot\tDot\n", "").replace("T\tbigdot\tBigDot\n", ""))
	check("#define SURFACE_SVG_TAG_COUNT 0" in inc and "\t{ NULL, 0 }" in inc, "no local names are not written as an empty table")
	# A read-only attribute with a setter that forwards: it takes a getter only, and must have a setter in the observation.
	refuses("a forwarding attribute with a setter function", CHROME, EXPOSE + "M\tCSSMarginRule\tstyle\tnative:get_style,set_style\n", "setter")
	inc = accepts("a forwarding attribute with a getter", CHROME, EXPOSE + "M\tCSSMarginRule\tstyle\tnative:get_style\n")
	check('"style", SURFACE_ATTRIBUTE_FORWARD, SURFACE_NATIVE, SURFACE_SYMBOL_NONE, SURFACE_IDL_OTHER, 0, 0, 0, 0.0, "cssText", get_style, NULL' in inc,
	      "a forwarding attribute is not written with its getter and the name it forwards to")
	refuses("a forwarding attribute that has no setter in the observation", CHROME.replace("style\tattr-rw", "style\tattr"), EXPOSE, "forwards")
	# A value iterable (an interface with a length attribute) takes the realm's Array.prototype methods.
	iterable_chrome = CHROME.replace("P\tDot\tconstructor\top\t0\t-", "P\tDot\tconstructor\top\t0\t-\nP\tDot\tlength\tattr\t-\tunsigned long\n"
	                                 "P\tDot\tentries\top\t0\t-\nP\tDot\t@@iterator\top\t0\t-")
	iterable = EXPOSE + "M\tDot\tlength\tnative:dot_length\nM\tDot\tentries\tarray\nM\tDot\t@@iterator\tarray\n"
	inc = accepts("a value iterable's array members", iterable_chrome, iterable)
	check('{ "entries", SURFACE_OPERATION, SURFACE_ARRAY, SURFACE_SYMBOL_NONE,' in inc and
	      '{ "@@iterator", SURFACE_OPERATION, SURFACE_ARRAY, SURFACE_SYMBOL_ITERATOR,' in inc, "an array member is not written as one")
	refuses("array for an interface with no length", iterable_chrome.replace("P\tDot\tlength\tattr\t-\tunsigned long\n", ""),
	        iterable.replace("M\tDot\tlength\tnative:dot_length\n", ""), "value iterable")
	refuses("array for a member that is no operation", iterable_chrome, iterable.replace("native:dot_length", "array"), "array is for the operations")
	refuses("rule 2: a value iterable's @@iterator has no M row", iterable_chrome, iterable.replace("M\tDot\t@@iterator\tarray\n", ""), "rule 2")

	# Other inputs that are wrong.
	refuses("an X row of a name that is not observed", CHROME, EXPOSE + "X\tNowhere\tlazy\tillegal\tnone\nR\tNowhere\tobject\n", "not a G row")
	refuses("an interface with no R row", CHROME, EXPOSE.replace("R\tPlain\tobject\n", ""), "no R row")
	refuses("a parent that is not the observed one", CHROME, EXPOSE.replace("surface:Plain", "object"), "observed parent")
	refuses("an M row of a member that is not observed", CHROME, EXPOSE + "M\tPlain\tnothing\tstub\n", "no such member")
	refuses("an M row of a constant", CHROME, EXPOSE + "M\tPlain\tLIMIT\tstub\n", "constant")
	refuses("a setter for a read-only attribute", CHROME, EXPOSE + "M\tPlain\tsize\tnative:get_size,set_size\n", "setter")
	refuses("a writable attribute without a setter", CHROME, EXPOSE + "M\tPlain\tname\tnative:get_name\n", "writable")
	refuses("a duplicate X row", CHROME, EXPOSE + "X\tPlain\tlazy\tillegal\tnone\n", "twice")
	refuses("a constant that is not a number", CHROME.replace("LIMIT\tconst\t7", "LIMIT\tconst\tNaN"), EXPOSE, "constant")
	refuses("a G row out of order", CHROME.replace("Plain\t1\tcw", "Plain\t2\tcw"), EXPOSE, "index")
	refuses("a missing observation", "", EXPOSE, "Plain")
	# Rule 4's exceptions: the touch events, whose objects the browser never has, are refused though the observation makes them with new.
	touch_chrome = CHROME + tsv("""
G  Touch  15  cw  iface
I  Touch  Object  1  new
P  Touch  constructor  op  1  -
P  Touch  identifier  attr  -  long
""")
	touch = EXPOSE + "X\tTouch\tlazy\tillegal\tnone\nR\tTouch\tobject\n"
	accepts("rule 4: an interface that is refused on purpose", touch_chrome, touch)
	other_chrome = touch_chrome.replace("Touch", "Toucher")
	other = EXPOSE + "X\tToucher\tlazy\tillegal\tnone\nR\tToucher\tobject\n"
	refuses("rule 4: an interface that is not one of them", other_chrome, other, "rule 4")
	# Rule 12: an event's construct names its parent interface, and the parents lead to Event or UIEvent.
	events_internal = INTERNAL.replace("\tBIND_INTERFACES", "\tBIND_EVENT,\n\tBIND_UI_EVENT,\n\tBIND_INTERFACES")
	events_chrome = CHROME + tsv("""
G  Note  15  cw  iface
G  SubNote  16  cw  iface
I  Note  Event  1  new
P  Note  constructor  op  1  -
P  Note  about  attr  -  Element?
I  SubNote  Note  1  new
P  SubNote  constructor  op  1  -
""")
	events = EXPOSE + ("X\tNote\tlazy\tevent:Event\twrap\nR\tNote\tbind:BIND_EVENT\nM\tNote\tabout\tnative:note_get\n"
	                   "X\tSubNote\tlazy\tevent:Note\twrap\nR\tSubNote\tsurface:Note\n")
	inc = accepts("rule 12: events built on Event and on an event of the table", events_chrome, events, internal=events_internal)
	check('"about", SURFACE_ATTRIBUTE, SURFACE_NATIVE, SURFACE_SYMBOL_NONE, SURFACE_IDL_ELEMENT, 1, 0, 0, 0.0, NULL, note_get, NULL' in inc,
	      "an Element attribute is not written with its type")
	check('SURFACE_CONSTRUCT_EVENT, SURFACE_INSTANCES_WRAP, SURFACE_PARENT_SURFACE' in inc and 'NULL, "Note",' in inc,
	      "an event built on a table interface is not written with its parent's name")
	refuses("rule 12: a parent init that is not there", events_chrome, events.replace("event:Event", "event:Nothing"), "rule 12", internal=events_internal)
	refuses("rule 12: a parent init that is not the parent", events_chrome, events.replace("event:Note", "event:Event"), "rule 12", internal=events_internal)
	refuses("rule 12: parents that do not lead to an event", events_chrome.replace("I  Note", "I  Note").replace("I\tNote\tEvent", "I\tNote\tPerformanceEntry"),
	        events.replace("event:Event", "event:PerformanceEntry").replace("BIND_EVENT\nM", "BIND_PERFORMANCE_ENTRY\nM"), "rule 12", internal=events_internal)
	# Rule 12: a GPUError of an event's init is a type the generic constructor handles.
	errored_chrome = events_chrome.replace("P\tNote\tabout\tattr\t-\tElement?\n", "P\tNote\tabout\tattr\t-\tElement?\nP\tNote\terror\tattr\t-\tGPUError\n")
	errored = events + "M\tNote\terror\tnative:bind_surface_event_get\n"
	inc = accepts("rule 12: a GPUError of an event", errored_chrome, errored, internal=events_internal)
	check('"error", SURFACE_ATTRIBUTE, SURFACE_NATIVE, SURFACE_SYMBOL_NONE, SURFACE_IDL_GPU_ERROR, 0, ' in inc,
	      "a GPUError attribute is not written with its type")
	# Rule 12: an event holds four values, of the types the generic constructor and getter handle.
	wide_chrome = events_chrome.replace("P\tSubNote\tconstructor\top\t1\t-\n",
	                                    "P\tSubNote\tconstructor\top\t1\t-\nP\tSubNote\tb\tattr\t-\tboolean\nP\tSubNote\tc\tattr\t-\tboolean\n"
	                                    "P\tSubNote\td\tattr\t-\tboolean\n")
	wide = events + "".join("M\tSubNote\t%s\tnative:bind_surface_event_get\n" % m for m in ("b", "c", "d"))
	accepts("rule 12: four values of an interface and its parent", wide_chrome, wide, internal=events_internal)
	five_chrome = wide_chrome.replace("P\tSubNote\td\tattr\t-\tboolean\n", "P\tSubNote\td\tattr\t-\tboolean\nP\tSubNote\te\tattr\t-\tboolean\n")
	refuses("rule 12: five values", five_chrome, wide + "M\tSubNote\te\tnative:bind_surface_event_get\n", "rule 12", internal=events_internal)
	long_chrome = wide_chrome.replace("P\tSubNote\tb\tattr\t-\tboolean", "P\tSubNote\tb\tattr\t-\tunsigned long")
	refuses("rule 12: a type an event does not handle", long_chrome, wide, "rule 12", internal=events_internal)

	# Script groups.
	scripted = EXPOSE.replace("native:tools_make", "script:tools")
	refuses("a script group with no source", CHROME, scripted, "surface-js/tools.js")
	refuses("a script group that names the global object", CHROME, scripted, "window", files={"surface-js/tools.js": "({ make: function () { return window; } })\n"})
	inc = accepts("a script group", CHROME, scripted, files={"surface-js/tools.js": "({ make: function () { return 1; } })\n"})
	check("#define SURFACE_GROUP_COUNT 1" in inc and '\t"tools",' in inc and
	      '\t{ "make", SURFACE_STATIC_OPERATION, SURFACE_SCRIPT, SURFACE_SYMBOL_NONE, SURFACE_IDL_NONE, 0, 1, 0, 0.0, NULL, NULL, NULL },' in inc and
	      "SURFACE_PARENT_OBJECT, 1, SURFACE_PARENT_OBJECT, 0, 0, 0, NULL, NULL, 13, 1 }, /* 3 */" in inc, "a script group is not written as group 1")
	# A member may be of another group than the one its interface's constructor uses.
	mixed = scripted.replace("M\tMaker\tvalue\tnative:maker_value", "M\tMaker\tvalue\tscript:other").replace("X\tMaker\tlazy\tnative:make_maker",
	                                                                                                "X\tMaker\tlazy\tscript:tools")
	inc = accepts("two script groups in one interface", CHROME, mixed, files={"surface-js/tools.js": "({})\n", "surface-js/other.js": "({})\n"})
	check('{ "value", SURFACE_ATTRIBUTE, SURFACE_SCRIPT, SURFACE_SYMBOL_NONE, SURFACE_IDL_DOUBLE, 0, 1, ' in inc and
	      "SURFACE_CONSTRUCT_SCRIPT, SURFACE_INSTANCES_WRAP, SURFACE_PARENT_OBJECT, 2, " in inc,
	      "a member and a constructor of two groups are not written with their groups")

	# Every group number of a member or an interface is one of the groups the table names, and the highest of them is the count.
	two = scripted.replace("M\tMaker\tvalue\tnative:maker_value", "M\tMaker\tvalue\tscript:alpha")
	for groups, expose, files, names in (
			(1, scripted, {"surface-js/tools.js": "({})\n"}, '\t"tools",\n};'),
			(2, two, {"surface-js/tools.js": "({})\n", "surface-js/alpha.js": "({})\n"}, '\t"alpha",\n\t"tools",\n};')):
		inc = accepts("%d script groups" % groups, CHROME, expose, files=files)
		members = inc[inc.find("surface_members[] = {"):inc.find("surface_interfaces[] = {")]
		interfaces = inc[inc.find("surface_interfaces[] = {"):inc.find("surface_svg_tags[]")]
		numbers = [int(n) for n in re.findall(r'^\t\{ "[^"]+", \w+, \w+, \w+, \w+, \d+, (\d+), ', members, re.MULTILINE)]
		numbers += [int(n) for n in re.findall(r'^\t\{ "\w+", \w+, \w+, \w+, \w+, \w+, (\d+), ', interfaces, re.MULTILINE)]
		check(("#define SURFACE_GROUP_COUNT %d\n" % groups) in inc and names in inc and max(numbers, default=0) == groups,
		      "%d script groups: the count, the names or the numbers %r differ" % (groups, numbers))

	# The committed table: the inputs write it again byte for byte, and a C compiler takes it.
	status = subprocess.run(["/usr/bin/python3", "-I", TOOL, "--check"], capture_output=True, text=True, timeout=60)
	check(status.returncode == 0, "gen-surface.py --check on the committed files exits %d: %s" % (status.returncode, status.stdout.strip()))
	compiler = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
	if compiler is None:
		print("skip: no C compiler for the committed table")
	else:
		source = os.path.join(WORK, "table.c")
		with open(source, "w", encoding="utf-8") as stream:
			stream.write('#include "bind/internal.h"\n#include "bind/surface.h"\n#include "bind/surface.inc"\n'
			             "unsigned long table_use(void)\n{\n\treturn sizeof(surface_globals) + sizeof(surface_group_names) + sizeof(surface_members) +\n"
			             "\t    sizeof(surface_interfaces) + sizeof(surface_svg_tags) + sizeof(surface_order);\n}\n")
		build = subprocess.run([compiler, "-std=c11", "-fsyntax-only", "-Wall", "-Wextra", "-Werror", "-pedantic", "-I" + ROOT, "-I" + LIBBROWSER,
		                        "-I" + os.path.join(ROOT, "userland", "desktop", "libmedia"), "-I" + os.path.join(ROOT, "include"),
		                        "-I" + os.path.join(ROOT, "apps", "keiland", "include"), source],
		                       capture_output=True, text=True, timeout=120)
		check(build.returncode == 0, "the committed surface.inc does not compile: " + build.stderr.strip()[:2000])

	shutil.rmtree(os.path.join(WORK, "case"), ignore_errors=True)
	print("%d checks, %d failed" % (checks, failures))
	print("browser-surface-gen-host-test: " + ("PASS" if failures == 0 else "FAIL"))
	return 1 if failures else 0


if __name__ == "__main__":
	sys.exit(main())
