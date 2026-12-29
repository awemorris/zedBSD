#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""Makes bind/intl-zones.inc, the table of the named time zones Intl knows.

  gen-intl-zones.py            write bind/intl-zones.inc
  gen-intl-zones.py --check    write nothing; compare it with the committed one

The zones are those of the C library's text (src/libc/timezone/zones/), read
and expanded by the C library's own tool (gen-zones.py), so that Intl and
localtime_r agree.  The table is an object literal the prelude evaluates when
a page first names a zone:

  zones: name -> { first: [minutes east, dst], changes: [instant, minutes
         east, dst, ...], from: instant, rule: [standard minutes, daylight
         minutes, start, end] or [standard minutes] }
  aliases: alias -> name

Instants are seconds since 1970-01-01T00:00Z.  Before the first change the
first kind holds; from "from" on the rule decides.  A start or end of a rule
is [kind, month or day, week, weekday, seconds] with kind 0 for Mm.w.d,
1 for Jn and 2 for n.

--check exits 0 if the file is as the script would write it, 1 if it
differs, and 2 if the zone files are wrong.  The output is committed; the
build does not run this script.
"""

import importlib.util
import json
import os
import sys

TOOLS_DIR = os.path.dirname(os.path.abspath(__file__))
LIBBROWSER = os.path.abspath(os.path.join(TOOLS_DIR, ".."))
ZONE_TOOL = os.path.abspath(os.path.join(LIBBROWSER, "..", "..", "..", "src", "libc", "timezone", "gen-zones.py"))
OUTPUT = os.path.join(LIBBROWSER, "bind", "intl-zones.inc")
RULE_KINDS = {"M": 0, "J": 1, "D": 2}


def load(name, path):
    """The module of a script of this tree (its file name has a hyphen, so it cannot be imported by name)."""
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def minutes(seconds, name):
    """Seconds east of UTC as whole minutes."""
    if seconds % 60 != 0:
        raise ValueError("zone %s: an offset is not a whole number of minutes" % name)
    return seconds // 60


def date_rule(rule):
    """A start or end of a rule as the table writes it."""
    kind, first, second, third, seconds = rule
    return [RULE_KINDS[kind], first, second, third, seconds]


def zone_entry(expanded):
    """One zone of the table."""
    name = expanded.name
    rule = expanded.last_rule
    changes = []
    for instant, kind in expanded.changes:
        changes.extend([instant, minutes(kind[0], name), kind[1]])
    last = [minutes(rule.east, name)]
    if rule.has_dst:
        last += [minutes(rule.dst_east, name), date_rule(rule.start), date_rule(rule.end)]
    return {
        "first": [minutes(expanded.first_kind[0], name), expanded.first_kind[1]],
        "changes": changes,
        "from": expanded.rule_from,
        "rule": last,
    }


def table_text(zone_tool):
    """The object literal of the table."""
    _version, zones, links = zone_tool.read_all(os.path.join(os.path.dirname(ZONE_TOOL), "zones"))
    out = ["({\n", "zones: {\n"]
    for zone in sorted(zones, key=lambda item: item.name):
        expanded = zone_tool.Expanded(zone)
        zone_tool.check_expanded(expanded)
        entry = json.dumps(zone_entry(expanded), separators=(",", ":"))
        out.append("%s:%s,\n" % (json.dumps(zone.name), entry))
    out.append("},\n")
    out.append("aliases: {\n")
    for alias in sorted(links):
        out.append("%s:%s,\n" % (json.dumps(alias), json.dumps(links[alias])))
    out.append("}\n})\n")
    return "".join(out)


def main(argv):
    check = False
    for arg in argv[1:]:
        if arg == "--check":
            check = True
        else:
            sys.stderr.write("usage: gen-intl-zones.py [--check]\n")
            return 2
    zone_tool = load("gen_zones", ZONE_TOOL)
    prelude_tool = load("gen_prelude", os.path.join(TOOLS_DIR, "gen-prelude.py"))
    try:
        text = table_text(zone_tool)
    except (zone_tool.ZoneError, ValueError, OSError) as error:
        sys.stderr.write("gen-intl-zones: %s\n" % error)
        return 2
    content = prelude_tool.make_inc("prelude_intl_zones",
                                    "/* Made by tools/gen-intl-zones.py from src/libc/timezone/zones/; edit those and run the script. */",
                                    text)

    current = prelude_tool.read_current(OUTPUT)
    if check:
        if current != content:
            print("gen-intl-zones: bind/intl-zones.inc differs")
            return 1
        print("gen-intl-zones: OK")
        return 0
    if current == content:
        print("gen-intl-zones: up to date")
        return 0
    with open(OUTPUT, "w", encoding="utf-8", newline="") as stream:
        stream.write(content)
    os.utime(os.path.join(LIBBROWSER, "bind", "prelude.c"))
    print("gen-intl-zones: wrote bind/intl-zones.inc")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
