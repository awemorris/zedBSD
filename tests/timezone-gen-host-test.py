#!/usr/bin/env python3
"""Host test of src/libc/timezone/gen-zones.py.

 python3 tests/timezone-gen-host-test.py [WORKDIR]

The tool must refuse a zone file that is wrong, expand eras into the instants
that were worked out by hand here, and write the committed
src/libc/timezone-data.c again byte for byte.  The last line is
`timezone-gen-host-test: PASS` or FAIL.

zedBSD
Copyright (C) 2026 Awe Morris
SPDX-License-Identifier: Zlib
"""
import importlib.util
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOOL = os.path.join(ROOT, "src", "libc", "timezone", "gen-zones.py")
COMMITTED = os.path.join(ROOT, "src", "libc", "timezone-data.c")
ZONES = os.path.join(ROOT, "src", "libc", "timezone", "zones")
WORK = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, "build", "tmp", "timezone-gen"))

failures = 0
checks = 0


def check(ok: bool, what: str) -> None:
	"""Records one check."""
	global failures, checks
	checks += 1
	if not ok:
		failures += 1
		print("FAIL: " + what)


def load():
	"""The tool as a module."""
	spec = importlib.util.spec_from_file_location("genzones", TOOL)
	module = importlib.util.module_from_spec(spec)
	spec.loader.exec_module(module)
	return module


def run(zone_text: str, name: str):
	"""Runs the tool on a directory of one file with the text; returns (code, stderr)."""
	directory = os.path.join(WORK, name)
	os.makedirs(directory, exist_ok=True)
	with open(os.path.join(directory, "Test"), "w", encoding="ascii") as stream:
		stream.write(zone_text)
	done = subprocess.run([sys.executable, TOOL, "--zones", directory, "--output", os.path.join(WORK, name + ".c")],
			      capture_output=True, text=True)
	return done.returncode, done.stderr


GOOD = "ZEDZONE 1\nversion 1\nzone Test/A\n\trule  1970-01-01T00:00Z JST-9\n"


def refused(body: str, what: str, word: str) -> None:
	"""Checks that the tool refuses the text, and says why."""
	code, error = run(body, "bad%d" % checks)
	check(code != 0 and word in error, "refuses %s (code %d, %r)" % (what, code, error.strip()[:100]))


def main() -> int:
	os.makedirs(WORK, exist_ok=True)

	# A good text is accepted, so that the refusals below are the faults' own.
	code, error = run(GOOD, "good")
	check(code == 0, "accepts a minimal zone (%r)" % error)

	# Mistakes in the text are refused.
	refused(GOOD.replace("ZEDZONE 1", "ZEDZONE 2"), "a wrong first line", "ZEDZONE 1")
	refused(GOOD.replace("1970-01-01T00:00Z", "1970-01-01 00:00"), "a time in another form", "a rule line is")
	refused(GOOD.replace("1970-01-01T00:00Z", "1970-02-30T00:00Z"), "a day that does not exist", "bad time")
	refused(GOOD.replace("1970-01-01T00:00Z", "1971-01-01T00:00Z"), "a first era after 1970", "1970-01-01T00:00Z")
	refused(GOOD.replace("rule  1970-01-01T00:00Z JST-9", "fixed 1970-01-01T00:00Z +09:00 JST"), "a last era that is fixed", "must be a rule")
	refused(GOOD + "\tfixed 1980-01-01T00:00Z +09:00 JST\n\trule  1979-01-01T00:00Z JST-9\n", "eras out of time order", "time order")
	refused(GOOD + "\trule  1970-01-01T00:00Z JST-9\n", "two eras at one time", "time order")
	refused(GOOD.replace("JST-9", "JS-9"), "an abbreviation of two letters", "bad name")
	refused(GOOD.replace("JST-9", "JSTJSTJ-9"), "an abbreviation of seven letters", "too long")
	refused(GOOD.replace("rule  1970-01-01T00:00Z JST-9", "fixed 1970-01-01T00:00Z +09:00 J1T\n\trule  1971-01-01T00:00Z JST-9"), "a fixed abbreviation with a digit", "abbreviation")
	refused(GOOD.replace("rule  1970-01-01T00:00Z JST-9", "fixed 1970-01-01T00:00Z +26:00 JST\n\trule  1971-01-01T00:00Z JST-9"), "an offset past 25 hours", "out of range")
	refused(GOOD.replace("JST-9", "JST-9JDT"), "a daylight name with no rule", "no start")
	refused(GOOD.replace("JST-9", "JST-9JDT,M13.1.0,M10.5.0"), "a month 13", "bad date rule")
	refused(GOOD.replace("JST-9", "JST-9JDT,M3.1.0,M10.5.0/25"), "a rule time of 25 hours", "out of range")
	refused(GOOD + "zone Test/A\n\trule  1970-01-01T00:00Z JST-9\n", "a zone defined twice", "already defined")
	refused(GOOD + "alias Test/B Test/Missing\n", "an alias with no zone", "not a zone")
	refused(GOOD + "alias Test/A Test/A\n", "an alias that is a zone name", "already a name")
	refused(GOOD + "alias Test/B Test/A\nalias Test/B Test/A\n", "an alias twice", "already a name")
	refused(GOOD.replace("Test/A", "../Test"), "a name with ..", "bad zone name")
	refused(GOOD.replace("Test/A", "/Test"), "a name that begins with /", "bad zone name")
	refused(GOOD.replace("Test/A", "Test//A"), "a name with //", "bad zone name")
	refused(GOOD.replace("Test/A", "Test A"), "a name with a space", "bad zone line")
	refused(GOOD + "colour red\n", "an unknown line", "unknown line")
	refused(GOOD.replace("version 1\n", ""), "a text with no version", "version")
	refused("ZEDZONE 1\nversion 1\n\trule  1970-01-01T00:00Z JST-9\n", "a rule outside a zone", "outside a zone")
	refused("ZEDZONE 1\nversion 1\nzone Test/A\n", "a zone with no era", "no era")

	# Two files that state different versions are refused.
	directory = os.path.join(WORK, "twoversions")
	os.makedirs(directory, exist_ok=True)
	with open(os.path.join(directory, "One"), "w", encoding="ascii") as stream:
		stream.write(GOOD)
	with open(os.path.join(directory, "Two"), "w", encoding="ascii") as stream:
		stream.write(GOOD.replace("version 1", "version 2").replace("Test/A", "Test/C"))
	done = subprocess.run([sys.executable, TOOL, "--zones", directory, "--output", os.path.join(WORK, "tv.c")], capture_output=True, text=True)
	check(done.returncode != 0 and "version" in done.stderr, "refuses files of two versions")

	# New York, worked out by hand: the instants of the changes of 1974, 1975 and 2007.
	module = load()
	new_york = (
		"ZEDZONE 1\nversion 1\nzone Test/New_York\n"
		"\trule  1970-01-01T00:00Z EST5EDT,M4.5.0,M10.5.0\n"
		"\tfixed 1974-01-06T07:00Z -04:00 EDT dst\n"
		"\tfixed 1974-10-27T06:00Z -05:00 EST\n"
		"\tfixed 1975-02-23T07:00Z -04:00 EDT dst\n"
		"\trule  1975-10-26T06:00Z EST5EDT,M4.5.0,M10.5.0\n"
		"\trule  1987-01-01T00:00Z EST5EDT,M4.1.0,M10.5.0\n"
		"\trule  2007-01-01T00:00Z EST5EDT,M3.2.0,M11.1.0\n")
	directory = os.path.join(WORK, "ny")
	os.makedirs(directory, exist_ok=True)
	with open(os.path.join(directory, "Test"), "w", encoding="ascii") as stream:
		stream.write(new_york)
	version, zones, links = module.read_all(directory)
	zone = module.Expanded(zones[0])
	edt = (-14400, 1, "EDT")
	est = (-18000, 0, "EST")
	check(zone.first_kind == est, "New York begins in EST")

	# The changes of 1974 to 1975 and of 2007, in seconds from the epoch, by hand.
	by_hand = {
		126687600: edt, 152085600: est, 162370800: edt, 183535200: est,
		1173596400: edt, 1194156000: est,
	}
	found = dict(zone.changes)
	for instant, kind in by_hand.items():
		check(found.get(instant) == kind, "New York changes to %s at %d" % (kind[2], instant))

	# The last rule governs from 2008, and the table has the changes of 2007 and none after.
	check(zone.rule_from == 1199145600, "the rule governs from 2008-01-01T00:00Z")
	check(max(found) == 1194156000, "the last change of the table is the one of November 2007")

	# 1970 had its first change on the last Sunday of April: 1970-04-26T07:00Z.
	check(found.get(9961200) == edt, "New York 1970 begins daylight time on 1970-04-26T07:00Z")

	# An alias and a zone are both found in the output, the alias sorted among the names.
	text = module.render(version, zones, {"Test/Eastern": "Test/New_York"})
	check("/* Test/Eastern */" in text and "/* Test/New_York */" in text, "the names of the output include the alias")

	# The tool leaves the committed table as it is: run again, the same bytes.
	again = os.path.join(WORK, "again.c")
	done = subprocess.run([sys.executable, TOOL, "--output", again], capture_output=True, text=True)
	check(done.returncode == 0, "the tool runs on the zone files (%r)" % done.stderr)
	with open(again, "rb") as one, open(COMMITTED, "rb") as two:
		check(one.read() == two.read(), "running the tool again gives the committed timezone-data.c byte for byte")

	if failures:
		print("timezone-gen-host-test: FAIL (%d of %d)" % (failures, checks))
		return 1
	print("%d checks" % checks)
	print("timezone-gen-host-test: PASS")
	return 0


if __name__ == "__main__":
	sys.exit(main())
