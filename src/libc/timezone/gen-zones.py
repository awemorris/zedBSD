#!/usr/bin/env python3
"""Generates the time zone table of zedBSD's libc.

 python3 src/libc/timezone/gen-zones.py

reads the zone files under src/libc/timezone/zones/ (the ZEDZONE 1 text of
docs/posix/zone-data.md) and writes src/libc/timezone-data.c.  The output
is committed; running this again must reproduce it exactly.

Only the zone files are read.  Each zone lists, in time order, the eras
the zone has lived through since 1970: a "rule" era follows a POSIX TZ
string, a "fixed" era holds one kind of local time.  This tool turns
every era into the instants at which the local time changes, checks that
the pieces fit together, and lays the result out as C tables.

  --zones DIR     read the zone files from DIR instead
  --output FILE   write FILE instead; "-" writes to standard output

zedBSD
Copyright (C) 2026 Awe Morris
SPDX-License-Identifier: Zlib
"""
from __future__ import annotations

import argparse
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ZONES_DIR = os.path.join(HERE, "zones")
OUT_DATA = os.path.join(HERE, "..", "timezone-data.c")

# The zone data begins at this instant; before it the first kind of local
# time is extended.
EPOCH_START = 0

# The largest instant a table entry can hold (a 32-bit unsigned count of
# seconds, which reaches the year 2106).
INSTANT_MAX = 0xFFFFFFFF

# The farthest an offset may lie from UTC, in seconds (25 hours).
OFFSET_LIMIT = 25 * 3600

# The longest zone name the system accepts.
NAME_MAX = 64

# How far past the beginning of the last rule era the self check looks.
CHECK_END = 4102444800  # 2100-01-01T00:00Z

HEADER = """/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

"""


class ZoneError(Exception):
	"""A mistake in the zone files."""


def days_from_civil(year: int, month: int, day: int) -> int:
	"""The number of days from 1970-01-01 to the given civil date.

	Procedure referenced: Howard Hinnant, "chrono-Compatible Low-Level
	Date Algorithms" (2021-09-01), days_from_civil,
	https://howardhinnant.github.io/date_algorithms.html, donated to the
	public domain by its author.
	"""
	year -= month <= 2
	era = year // 400
	yoe = year - era * 400
	doy = (153 * (month + (-3 if month > 2 else 9)) + 2) // 5 + day - 1
	doe = yoe * 365 + yoe // 4 - yoe // 100 + doy
	return era * 146097 + doe - 719468


def civil_from_days(days: int) -> tuple[int, int, int]:
	"""The civil date (year, month, day) of a day count from 1970-01-01.

	Procedure referenced: Howard Hinnant, "chrono-Compatible Low-Level
	Date Algorithms" (2021-09-01), civil_from_days,
	https://howardhinnant.github.io/date_algorithms.html, donated to the
	public domain by its author.
	"""
	days += 719468
	era = days // 146097
	doe = days - era * 146097
	yoe = (doe - doe // 1460 + doe // 36524 - doe // 146096) // 365
	year = yoe + era * 400
	doy = doe - (365 * yoe + yoe // 4 - yoe // 100)
	mp = (5 * doy + 2) // 153
	day = doy - (153 * mp + 2) // 5 + 1
	month = mp + (3 if mp < 10 else -9)
	return year + (month <= 2), month, day


def leap_year(year: int) -> bool:
	"""Whether the year has a February 29."""
	return year % 4 == 0 and (year % 100 != 0 or year % 400 == 0)


def year_of(instant: int) -> int:
	"""The year, in UTC, that an instant falls in."""
	return civil_from_days(instant // 86400)[0]


def format_instant(instant: int) -> str:
	"""An instant in the form the zone files use."""
	days, rest = divmod(instant, 86400)
	year, month, day = civil_from_days(days)
	return "%04d-%02d-%02dT%02d:%02dZ" % (year, month, day, rest // 3600, rest % 3600 // 60)


def parse_instant(text: str) -> int:
	"""The instant of a YYYY-MM-DDTHH:MMZ text."""
	found = re.fullmatch(r"(\d{4})-(\d\d)-(\d\d)T(\d\d):(\d\d)Z", text)
	if found is None:
		raise ZoneError("bad time %r" % text)
	year, month, day, hour, minute = (int(group) for group in found.groups())
	if not (1 <= month <= 12 and 1 <= day <= 31 and hour < 24 and minute < 60):
		raise ZoneError("bad time %r" % text)
	if day > days_in_month(year, month):
		raise ZoneError("bad time %r" % text)
	return days_from_civil(year, month, day) * 86400 + hour * 3600 + minute * 60


def days_in_month(year: int, month: int) -> int:
	"""How many days the month has."""
	if month == 12:
		return 31
	return days_from_civil(year, month + 1, 1) - days_from_civil(year, month, 1)


def parse_east(text: str) -> int:
	"""The seconds east of UTC in a +HH:MM text."""
	found = re.fullmatch(r"([+-])(\d\d):(\d\d)", text)
	if found is None:
		raise ZoneError("bad offset %r" % text)
	value = int(found.group(2)) * 3600 + int(found.group(3)) * 60
	if int(found.group(3)) >= 60:
		raise ZoneError("bad offset %r" % text)
	east = -value if found.group(1) == "-" else value
	if abs(east) > OFFSET_LIMIT:
		raise ZoneError("offset %r is out of range" % text)
	return east


def check_abbr(text: str) -> str:
	"""The abbreviation of a text that is in the POSIX form: 3 to 6 letters, or <...>."""
	if re.fullmatch(r"[A-Za-z]{3,6}", text):
		return text
	found = re.fullmatch(r"<([A-Za-z0-9+-]{3,6})>", text)
	if found is not None:
		return found.group(1)
	raise ZoneError("bad abbreviation %r" % text)


def name_valid(name: str) -> bool:
	"""Whether a zone name is one the system's /etc/timezone rule accepts."""
	if not 1 <= len(name) <= NAME_MAX:
		return False
	if name[0] in "/-":
		return False
	if ".." in name or "//" in name:
		return False
	return re.fullmatch(r"[A-Za-z0-9/_+-]+", name) is not None


class Rule:
	"""A POSIX TZ string, read the way the C library reads it."""

	def __init__(self, text: str):
		self.text = text
		rest = text
		self.std, rest = self.take_name(rest)
		self.east, rest = self.take_offset(rest)
		self.east = -self.east
		self.dst = self.std
		self.dst_east = self.east
		self.has_dst = False
		self.start = None
		self.end = None
		if rest == "":
			return
		self.dst, rest = self.take_name(rest)
		self.has_dst = True
		self.dst_east = self.east + 3600
		if rest != "" and rest[0] != ",":
			self.dst_east, rest = self.take_offset(rest)
			self.dst_east = -self.dst_east
		if not rest.startswith(","):
			raise ZoneError("rule %r has no start and end" % text)
		self.start, rest = self.take_rule(rest[1:])
		if not rest.startswith(","):
			raise ZoneError("rule %r has no end" % text)
		self.end, rest = self.take_rule(rest[1:])
		if rest != "":
			raise ZoneError("rule %r has trailing text" % text)

	@staticmethod
	def take_name(text: str) -> tuple[str, str]:
		found = re.match(r"([A-Za-z]{3,})|<([^>]{3,})>", text)
		if found is None:
			raise ZoneError("bad name in rule %r" % text)
		name = found.group(1) or found.group(2)
		if len(name) > 6:
			raise ZoneError("name %r is too long" % name)
		return name, text[found.end():]

	@staticmethod
	def take_offset(text: str) -> tuple[int, str]:
		"""The seconds a POSIX offset states (positive to the west) and the rest."""
		found = re.match(r"([+-]?)(\d+)(?::(\d+))?(?::(\d+))?", text)
		if found is None:
			raise ZoneError("bad offset in rule %r" % text)
		hours = int(found.group(2))
		minutes = int(found.group(3) or 0)
		seconds = int(found.group(4) or 0)
		if hours > 24 or minutes > 59 or seconds > 59:
			raise ZoneError("offset in rule %r is out of range" % text)
		value = hours * 3600 + minutes * 60 + seconds
		if found.group(1) == "-":
			value = -value
		return value, text[found.end():]

	@staticmethod
	def take_rule(text: str) -> tuple[tuple[str, int, int, int, int], str]:
		"""A date rule of the TZ string: (kind, first, second, third, seconds)."""
		found = re.match(r"M(\d+)\.(\d+)\.(\d+)|J(\d+)|(\d+)", text)
		if found is None:
			raise ZoneError("bad date rule in %r" % text)
		if found.group(1) is not None:
			month, week, day = int(found.group(1)), int(found.group(2)), int(found.group(3))
			if not (1 <= month <= 12 and 1 <= week <= 5 and 0 <= day <= 6):
				raise ZoneError("bad date rule in %r" % text)
			kind, first, second, third = "M", month, week, day
		elif found.group(4) is not None:
			first = int(found.group(4))
			if not 1 <= first <= 365:
				raise ZoneError("bad date rule in %r" % text)
			kind, second, third = "J", 0, 0
		else:
			first = int(found.group(5))
			if not 0 <= first <= 365:
				raise ZoneError("bad date rule in %r" % text)
			kind, second, third = "D", 0, 0
		rest = text[found.end():]
		seconds = 2 * 3600
		if rest.startswith("/"):
			value, rest = Rule.take_offset(rest[1:])
			seconds = value
		return (kind, first, second, third, seconds), rest

	def yday(self, year: int, rule) -> int:
		"""The day of the year (from 0) a date rule falls on."""
		kind, first, second, third, _seconds = rule
		if kind == "D":
			return first
		if kind == "J":
			return first - 1 + (1 if leap_year(year) and first >= 60 else 0)
		start = days_from_civil(year, first, 1)
		weekday = (start + 4) % 7
		day = 1 + (third - weekday + 7) % 7 + 7 * (second - 1)
		if second == 5:
			following = days_from_civil(year + 1, 1, 1) if first == 12 else days_from_civil(year, first + 1, 1)
			while day > following - start:
				day -= 7
		return start - days_from_civil(year, 1, 1) + day - 1

	def edges(self, year: int) -> tuple[int, int]:
		"""The instants daylight saving time starts and ends in a year."""
		year_start = days_from_civil(year, 1, 1) * 86400
		start = year_start + self.yday(year, self.start) * 86400 + self.start[4] - self.east
		end = year_start + self.yday(year, self.end) * 86400 + self.end[4] - self.dst_east
		return start, end

	def is_dst(self, instant: int) -> bool:
		"""Whether daylight saving time is in force at an instant."""
		if not self.has_dst:
			return False
		year = year_of(instant + self.east)
		start, end = self.edges(year)
		if start < end:
			return start <= instant < end
		return instant >= start or instant < end

	def kind_at(self, instant: int) -> tuple[int, int, str]:
		"""The kind of local time (east, isdst, abbreviation) in force at an instant."""
		if self.is_dst(instant):
			return (self.dst_east, 1, self.dst)
		return (self.east, 0, self.std)


class Zone:
	"""One zone as read: its name and its eras."""

	def __init__(self, name: str, where: str):
		self.name = name
		self.where = where
		self.eras: list[tuple] = []


def read_file(path: str, version_seen: list[str]) -> tuple[list[Zone], list[tuple[str, str, str]]]:
	"""Reads one zone file: the zones in it and its (name, target, where) aliases."""
	zones: list[Zone] = []
	aliases: list[tuple[str, str, str]] = []
	current = None
	with open(path, encoding="utf-8") as stream:
		lines = stream.read().split("\n")
	if lines and lines[-1] == "":
		lines.pop()
	if not lines or lines[0] != "ZEDZONE 1":
		raise ZoneError("%s: the first line must be ZEDZONE 1" % path)
	for number, line in enumerate(lines[1:], 2):
		where = "%s:%d" % (path, number)
		text = line.split("#", 1)[0].rstrip()
		if text == "":
			continue
		words = text.split()
		try:
			if words[0] == "version":
				if len(words) != 2:
					raise ZoneError("version takes one word")
				version_seen.append(words[1])
			elif words[0] == "zone":
				if len(words) != 2 or text[0] != "z":
					raise ZoneError("bad zone line")
				current = Zone(words[1], where)
				zones.append(current)
			elif words[0] == "alias":
				if len(words) != 3 or text[0] != "a":
					raise ZoneError("bad alias line")
				aliases.append((words[1], words[2], where))
				current = None
			elif words[0] == "rule":
				if current is None or text[0] not in " \t":
					raise ZoneError("rule outside a zone")
				if len(words) != 3:
					raise ZoneError("a rule line is: rule TIME TZSTRING")
				current.eras.append(("rule", parse_instant(words[1]), Rule(words[2]), where))
			elif words[0] == "fixed":
				if current is None or text[0] not in " \t":
					raise ZoneError("fixed outside a zone")
				if len(words) not in (4, 5) or (len(words) == 5 and words[4] != "dst"):
					raise ZoneError("a fixed line is: fixed TIME OFFSET ABBR [dst]")
				kind = (parse_east(words[2]), 1 if len(words) == 5 else 0, check_abbr(words[3]))
				current.eras.append(("fixed", parse_instant(words[1]), kind, where))
			else:
				raise ZoneError("unknown line")
		except ZoneError as error:
			raise ZoneError("%s: %s" % (where, error)) from None
	return zones, aliases


def read_all(directory: str) -> tuple[str, list[Zone], dict[str, str]]:
	"""Reads every zone file of a directory: (version, zones, alias -> zone name)."""
	versions: list[str] = []
	zones: list[Zone] = []
	aliases: list[tuple[str, str, str]] = []
	names = sorted(os.listdir(directory))
	if not names:
		raise ZoneError("%s has no zone files" % directory)
	for entry in names:
		path = os.path.join(directory, entry)
		if not os.path.isfile(path):
			continue
		more_zones, more_aliases = read_file(path, versions)
		zones += more_zones
		aliases += more_aliases
	if len(set(versions)) != 1:
		raise ZoneError("the zone files must state one and the same version")
	taken: dict[str, str] = {}
	for zone in zones:
		if not name_valid(zone.name):
			raise ZoneError("%s: bad zone name %r" % (zone.where, zone.name))
		if zone.name in taken:
			raise ZoneError("%s: zone %s is already defined" % (zone.where, zone.name))
		taken[zone.name] = zone.where
	by_name = {zone.name for zone in zones}
	links: dict[str, str] = {}
	for name, target, where in aliases:
		if not name_valid(name):
			raise ZoneError("%s: bad alias name %r" % (where, name))
		if name in taken:
			raise ZoneError("%s: alias %s is already a name" % (where, name))
		if target not in by_name:
			raise ZoneError("%s: alias %s points at %s, which is not a zone" % (where, name, target))
		taken[name] = where
		links[name] = target
	return versions[0], zones, links


class Expanded:
	"""A zone turned into the instants of its changes."""

	def __init__(self, zone: Zone):
		self.name = zone.name
		self.first_kind = None
		self.changes: list[tuple[int, tuple[int, int, str]]] = []
		self.last_rule = None
		self.rule_from = 0
		self.final_kind = None
		self.expand(zone)

	def expand(self, zone: Zone) -> None:
		"""Works out the changes of the eras, and checks that the eras fit."""
		eras = zone.eras
		if not eras:
			raise ZoneError("%s: zone %s has no era" % (zone.where, zone.name))
		if eras[0][1] != EPOCH_START:
			raise ZoneError("%s: the first era of %s must begin at 1970-01-01T00:00Z" % (eras[0][3], zone.name))
		if eras[-1][0] != "rule":
			raise ZoneError("%s: the last era of %s must be a rule" % (eras[-1][3], zone.name))
		for before, after in zip(eras, eras[1:]):
			if not before[1] < after[1]:
				raise ZoneError("%s: the eras of %s are not in time order" % (after[3], zone.name))
		if eras[-1][1] > INSTANT_MAX:
			raise ZoneError("%s: the time is past 2106" % eras[-1][3])
		current = None
		for index, era in enumerate(eras):
			start = era[1]
			if era[0] == "fixed":
				kind = era[2]
				self.note(start, kind, current)
				current = kind
				continue
			rule = era[2]
			kind = rule.kind_at(start)
			self.note(start, kind, current)
			current = kind
			if index + 1 < len(eras):
				limit = eras[index + 1][1]
			else:
				limit = days_from_civil(year_of(start) + 1, 1, 1) * 86400
				self.last_rule = rule
				self.rule_from = start if not rule.has_dst else limit
			if rule.has_dst:
				current = self.walk(rule, start, limit, current, zone)
		self.final_kind = current
		self.check_last_kind(zone)

	def note(self, instant: int, kind, current) -> None:
		"""Records the kind of local time that begins at an instant, if it is a change."""
		if current is None:
			self.first_kind = kind
			return
		if kind != current:
			self.changes.append((instant, kind))

	def walk(self, rule: Rule, start: int, limit: int, current, zone: Zone):
		"""Records the changes a rule makes between start and limit; returns the last kind."""
		candidates = set()
		for year in range(year_of(start) - 1, year_of(limit) + 2):
			begin, finish = rule.edges(year)
			candidates.add(begin)
			candidates.add(finish)
		for instant in sorted(candidates):
			if not start < instant < limit:
				continue
			if instant > INSTANT_MAX:
				raise ZoneError("zone %s has a change past 2106" % zone.name)
			kind = rule.kind_at(instant)
			if kind != current:
				self.changes.append((instant, kind))
				current = kind
		return current

	def check_last_kind(self, zone: Zone) -> None:
		"""Checks that the last rule carries on from the last explicit change."""
		rule = self.last_rule
		if rule.kind_at(self.rule_from) != self.final_kind:
			raise ZoneError("zone %s: the last rule does not continue the changes before it" % zone.name)
		if rule.has_dst and rule.kind_at(self.rule_from - 1) != self.final_kind:
			raise ZoneError("zone %s: the last rule does not continue the changes before it" % zone.name)

	def kind_at(self, instant: int) -> tuple[int, int, str]:
		"""The kind of local time at an instant, as the C library works it out."""
		if instant >= self.rule_from:
			return self.last_rule.kind_at(instant)
		kind = self.first_kind
		for when, found in self.changes:
			if when > instant:
				break
			kind = found
		return kind


def check_expanded(zone_data: Expanded) -> None:
	"""Samples the table against the last rule well past it."""
	rule = zone_data.last_rule
	instant = zone_data.rule_from
	while instant < CHECK_END:
		if zone_data.kind_at(instant) != rule.kind_at(instant):
			raise ZoneError("zone %s: the table and the rule differ at %d" % (zone_data.name, instant))
		instant += 3 * 86400 + 5400


class Pool:
	"""The text pool: strings stored once, each found by its offset."""

	def __init__(self):
		self.data = bytearray(b"\0")
		self.offsets: dict[str, int] = {"": 0}

	def add(self, text: str) -> int:
		"""The offset of a string, adding it when new."""
		if text not in self.offsets:
			self.offsets[text] = len(self.data)
			self.data += text.encode("ascii") + b"\0"
		return self.offsets[text]


def c_string(data: bytes) -> list[str]:
	"""The pool as lines of C string literals, one string to a line."""
	lines = []
	for piece in data.split(b"\0")[:-1]:
		lines.append("\t\"%s\\0\"" % piece.decode("ascii"))
	return lines


def render(version: str, zones: list[Zone], links: dict[str, str]) -> str:
	"""The C text of timezone-data.c for the zones."""
	expanded = [Expanded(zone) for zone in sorted(zones, key=lambda item: item.name)]
	for item in expanded:
		check_expanded(item)
	pool = Pool()
	kinds: list[tuple[int, int, str]] = []
	index_of: dict[tuple[int, int, str], int] = {}

	def kind_index(kind) -> int:
		if kind not in index_of:
			index_of[kind] = len(kinds)
			kinds.append(kind)
		return index_of[kind]

	instants: list[int] = []
	changes: list[int] = []
	records = []
	for item in expanded:
		first_kind = kind_index(item.first_kind)
		first = len(instants)
		for when, kind in item.changes:
			instants.append(when)
			changes.append(kind_index(kind))
		rule = item.last_rule
		records.append({
			"name": item.name,
			"rule_from": item.rule_from,
			"first": first,
			"count": len(instants) - first,
			"first_kind": first_kind,
			"rule": rule.text,
			"std": rule.std,
			"dst": rule.dst,
		})
	if len(kinds) > 255:
		raise ZoneError("too many kinds of local time for 8 bits")
	if len(instants) > 65535:
		raise ZoneError("too many changes for 16 bits")
	kind_rows = []
	for east, isdst, abbr in kinds:
		kind_rows.append((east, pool.add(abbr), isdst))
	zone_rows = []
	for number, record in enumerate(records):
		record["number"] = number
		record["rule_offset"] = pool.add(record["rule"])
		record["std_offset"] = pool.add(record["std"])
		record["dst_offset"] = pool.add(record["dst"])
		zone_rows.append(record)
	number_of = {record["name"]: record["number"] for record in records}
	name_rows = []
	for name in sorted(list(number_of) + list(links)):
		target = number_of[name] if name in number_of else number_of[links[name]]
		name_rows.append((pool.add(name), target))
	if len(pool.data) > 65535:
		raise ZoneError("the text pool is too large for 16 bits")

	out = [HEADER]
	out.append("/*\n * The time zone table of the C library.\n *\n"
		   " * Generated by src/libc/timezone/gen-zones.py from the files under\n"
		   " * src/libc/timezone/zones/; do not edit.  Data version %s.\n"
		   " *\n"
		   " * Each zone is the kinds of local time it has had since 1970 and the\n"
		   " * instants at which it changed from one to the next, then the POSIX TZ\n"
		   " * string it follows from rule_from on.  Before the first change the first\n"
		   " * kind holds.\n */\n\n" % version)
	out.append("#include <stdint.h>\n\n#include \"timezone-internal.h\"\n\n")
	out.append("/*\n * The text the other tables point into: abbreviations, rule strings and\n"
		   " * names, each stored once.  An offset of 0 is the empty string.\n */\n")
	out.append("const char __libc_tz_text[%d] =\n%s;\n\n" % (len(pool.data), "\n".join(c_string(bytes(pool.data)))))
	out.append("/*\n * The kinds of local time: the offset east of UTC, the abbreviation (an\n"
		   " * offset into the text) and whether it is daylight saving time.\n */\n")
	out.append("const struct zed_tz_kind __libc_tz_kind[%d] = {\n" % len(kind_rows))
	for east, abbr, isdst in kind_rows:
		out.append("\t{ %d, %d, %d, 0 },\n" % (east, abbr, isdst))
	out.append("};\n\n")
	out.append("/*\n * The instants at which the zones change, in seconds from the epoch;\n"
		   " * ascending inside each zone.\n */\n")
	out.append("const uint32_t __libc_tz_instant[%d] = {\n" % max(len(instants), 1))
	out.append(wrap_numbers(instants or [0], 6, "u"))
	out.append("};\n\n")
	out.append("/*\n * The kind each change in __libc_tz_instant leads to.\n */\n")
	out.append("const uint8_t __libc_tz_change[%d] = {\n" % max(len(changes), 1))
	out.append(wrap_numbers(changes or [0], 20, ""))
	out.append("};\n\n")
	out.append("/*\n * The zones, in the order of their names.\n */\n")
	out.append("const struct zed_tz_zone __libc_tz_zone[%d] = {\n" % len(zone_rows))
	for row in zone_rows:
		out.append("\t/* %s */\n\t{ %du, %d, %d, %d, %d, %d, %d, 0 },\n" % (
			row["name"], row["rule_from"], row["first"], row["count"], row["rule_offset"],
			row["std_offset"], row["dst_offset"], row["first_kind"]))
	out.append("};\n\n")
	out.append("/*\n * Every name a zone is asked for by, aliases too, sorted by the byte\n"
		   " * order of the name so that a name is found by bisection.\n */\n")
	out.append("const struct zed_tz_name __libc_tz_name[%d] = {\n" % len(name_rows))
	for (name_offset, target), name in zip(name_rows, sorted(list(number_of) + list(links))):
		out.append("\t{ %d, %d },\t/* %s */\n" % (name_offset, target, name))
	out.append("};\n\n")
	out.append("/* How many zones there are, and how many names. */\n")
	out.append("const unsigned int __libc_tz_zone_count = %d;\n" % len(zone_rows))
	out.append("const unsigned int __libc_tz_name_count = %d;\n" % len(name_rows))
	return "".join(out)


def wrap_numbers(numbers: list[int], per_line: int, suffix: str) -> str:
	"""Numbers, several to a line, as the body of a C array."""
	lines = []
	for start in range(0, len(numbers), per_line):
		lines.append("\t" + ", ".join("%d%s" % (n, suffix) for n in numbers[start:start + per_line]) + ",\n")
	return "".join(lines)


def main(argv: list[str]) -> int:
	"""Reads the zone files and writes the C table."""
	parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
	parser.add_argument("--zones", default=ZONES_DIR)
	parser.add_argument("--output", default=OUT_DATA)
	arguments = parser.parse_args(argv)
	try:
		version, zones, links = read_all(arguments.zones)
		text = render(version, zones, links)
	except ZoneError as error:
		print("gen-zones: %s" % error, file=sys.stderr)
		return 1
	if arguments.output == "-":
		sys.stdout.write(text)
	else:
		with open(arguments.output, "w", encoding="ascii", newline="\n") as stream:
			stream.write(text)
	return 0


if __name__ == "__main__":
	sys.exit(main(sys.argv[1:]))
