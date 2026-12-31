#!/usr/bin/python3
# A fake of Microsoft Graph's calendars for tests/online-fake/server.py: the
# list of calendars, paged with a link, the calendar view of one calendar,
# whole or as a delta, one event or turn by its id, the turns of one series
# ("instances", cut by where the turns are now), a master with its changed and
# removed turns, and a new event of a calendar, with the header a real request
# needs.  Series are expanded on the clock of their zone.  PATCH and DELETE of a
# turn change or remove that turn alone; a turn moved over the one before or
# after it is refused.  An invitation is answered with accept, tentativelyAccept
# or decline, which mails its organizer when asked to.  A rule of the server's
# plan may give "next_link" to send another next link.
#
# Data: {"calendars":[...], "page_size": N, "events":[{"id", "calendar",
# "type": "single"|"series", "subject", "location", "start", "end", "zone",
# "all_day", "rule": {"pattern","range"}, "changes": {"YYYY-MM-DD": {...}},
# "cancelled": ["YYYY-MM-DD"], "fields": {...}, "body_size": N}],
# "master_in_delta": true, "no_delta": ["calendar id"], "page": N,
# "repeat": "same"|"conflict"|"forget", "account": "address",
# "ignore_match": true, "patch_error": "code", "answer_delay": N,
# "decline_removes": true,
# "meddle": {"id", "set": {...}, "times": N}}.  "meddle" of a turn's id sets
# members of that turn's change.
#
# Every event carries a version in its etag; PATCH and DELETE answer 412 when
# If-Match names another one, unless "ignore_match".  "meddle" changes an event
# right after it was read, as somebody else would.
#
# A new event with the transactionId of one made before is answered with that
# one ("same"), refused with 409 ("conflict") or made a second time
# ("forget").  get_stats gives the events made and the requests that repeated
# a mark, get_data the bodies received, the changes, removals and answers made,
# the events left, the mails sent to other people and the lines of the events
# ("title|MM-DDTHH:MM" in UTC, from 2027-01-01 to 2027-04-01).
#
# With "cancelled_shift" N the days a master names as removed are N days off,
# as a service that counted them in another zone would give them.
#
# With "answer_delay" N an answer is told by the event's reads only after N of
# them; with "decline_removes" a declined invitation is taken away.
#
# Delta links carry "<generation>.<number>.<start>.<end>", next links
# "<generation>.<snapshot>.<position>"; "expire_marks" starts a new
# generation, after which the older links answer 410.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import calendar as month_days
import datetime
import json
import re
import threading
import urllib.parse
import zoneinfo

JSON_HEADERS = {"Content-Type": "application/json"}
UTC = datetime.timezone.utc
DAY_NAMES = ["monday", "tuesday", "wednesday", "thursday", "friday", "saturday", "sunday"]

# The zones a request may name, and the names they are counted by.
ZONES = {"UTC": "UTC", "Tokyo Standard Time": "Asia/Tokyo", "Romance Standard Time": "Europe/Paris",
         "Eastern Standard Time": "America/New_York", "Asia/Tokyo": "Asia/Tokyo"}


def reply(status, value):
    return (status, dict(JSON_HEADERS), json.dumps(value, separators=(",", ":")).encode("utf-8"))


def error_reply(status, code):
    return reply(status, {"error": {"code": code, "message": code}})


def local(text):
    return datetime.datetime.fromisoformat(text)


def to_utc(clock, zone):
    return clock.replace(tzinfo=zoneinfo.ZoneInfo(zone)).astimezone(UTC).replace(tzinfo=None)


def graph_time(clock):
    return {"dateTime": clock.strftime("%Y-%m-%dT%H:%M:%S.0000000"), "timeZone": "UTC"}


def stamp(clock):
    return clock.strftime("%Y-%m-%dT%H:%M:%SZ")


def occurrence_days(rule, until):
    """The local dates of a series, from its range's start to before until."""
    pattern = rule["pattern"]
    span = rule["range"]
    first = datetime.date.fromisoformat(span["startDate"])
    interval = int(pattern.get("interval", 1))
    days = []
    day = first
    while day < until and len(days) < 5000:
        kind = pattern["type"]
        hit = False
        if kind == "daily":
            hit = (day - first).days % interval == 0
        elif kind == "weekly":
            week = (day - (first - datetime.timedelta(days=(first.weekday() + 1) % 7))).days // 7
            hit = week % interval == 0 and DAY_NAMES[day.weekday()] in pattern.get("daysOfWeek", [])
        elif kind == "absoluteYearly":
            hit = ((day.year - first.year) % interval == 0 and day.month == int(pattern["month"])
                   and day.day == int(pattern["dayOfMonth"]))
        elif kind == "absoluteMonthly":
            months = (day.year - first.year) * 12 + day.month - first.month
            last = month_days.monthrange(day.year, day.month)[1]
            hit = months % interval == 0 and day.day == min(int(pattern["dayOfMonth"]), last)
        if hit:
            if span.get("type") == "endDate" and day > datetime.date.fromisoformat(span["endDate"]):
                break
            days.append(day)
            if span.get("type") == "numbered" and len(days) >= int(span["numberOfOccurrences"]):
                break
        day += datetime.timedelta(days=1)
    return days


class CalendarStore:
    def __init__(self):
        self.lock = threading.Lock()
        self.calendars = []
        self.page_size = 100
        self.events = {}
        self.master_in_delta = True
        self.no_delta = []
        self.page = 0
        self.sequence = 0
        self.log = []
        self.generation = 1
        self.snapshots = {}
        self.snapshot_count = 0
        self.repeat = "same"
        self.marks = {}
        self.bodies = []
        self.mails = {}
        self.created = 0
        self.duplicates = 0
        self.account = "user@example.com"
        self.ignore_match = False
        self.patch_error = None
        self.meddle = None
        self.patches = []
        self.removals = []
        self.answers = []
        self.answer_delay = 0
        self.decline_removes = False
        self.cancelled_shift = 0

    def load(self, data):
        with self.lock:
            self.calendars = [dict(c) for c in data.get("calendars", [])]
            self.page_size = int(data.get("page_size", 100))
            self.events = {e["id"]: json.loads(json.dumps(e)) for e in data.get("events", [])}
            self.master_in_delta = bool(data.get("master_in_delta", True))
            self.no_delta = list(data.get("no_delta", []))
            self.page = int(data.get("page", 0))
            self.repeat = data.get("repeat", "same")
            self.account = data.get("account", "user@example.com")
            self.ignore_match = bool(data.get("ignore_match", False))
            self.patch_error = data.get("patch_error")
            self.meddle = json.loads(json.dumps(data.get("meddle")))
            self.patches = []
            self.removals = []
            self.answers = []
            self.answer_delay = int(data.get("answer_delay", 0))
            self.decline_removes = bool(data.get("decline_removes", False))
            self.cancelled_shift = int(data.get("cancelled_shift", 0))
            self.marks = {}
            self.bodies = []
            self.mails = {}
            self.created = 0
            self.duplicates = 0
            self.log = []
            self.snapshots = {}
            self.generation += 1

    def change(self, payload):
        op = payload.get("op")
        if op == "load":
            self.load(payload.get("data", {}))
            return
        with self.lock:
            if op == "calendar_put":
                entry = dict(payload["calendar"])
                for index, old in enumerate(self.calendars):
                    if old["id"] == entry["id"]:
                        self.calendars[index] = entry
                        return
                self.calendars.append(entry)
            elif op == "calendar_remove":
                self.calendars = [c for c in self.calendars if c["id"] != payload["id"]]
            elif op == "event_put":
                event = json.loads(json.dumps(payload["event"]))
                old = self.events.get(event["id"])
                if old:
                    event["version"] = old.get("version", 1) + 1
                ids = self.element_ids(old)
                self.events[event["id"]] = event
                self.note(event["calendar"], ids + self.element_ids(event))
            elif op == "event_remove":
                old = self.events.pop(payload["id"], None)
                if old:
                    self.note(old["calendar"], self.element_ids(old))
            elif op == "meddle":
                self.meddle = dict(payload["meddle"])
            elif op == "event_set":
                self.set_fields(self.events[payload["id"]], payload["set"])
            elif op in ("turn_change", "turn_cancel"):
                event = self.events[payload["id"]]
                event["version"] = event.get("version", 1) + 1
                if op == "turn_change":
                    event.setdefault("changes", {})[payload["date"]] = payload["change"]
                else:
                    event.setdefault("cancelled", []).append(payload["date"])
                self.note(event["calendar"], [self.turn_id(event, payload["date"])])
            elif op == "expire_marks":
                self.generation += 1
                self.snapshots = {}

    def note(self, calendar_id, ids):
        self.sequence += 1
        self.log.append((self.sequence, calendar_id, ids))

    def set_fields(self, event, values):
        """Somebody else's change of an event: its members, or its fields."""
        for key, value in values.items():
            if key == "fields":
                event.setdefault("fields", {}).update(value)
            else:
                event[key] = value
        event["version"] = event.get("version", 1) + 1
        self.note(event["calendar"], self.element_ids(event))

    def turn_id(self, event, day):
        return f"{event['id']}.o.{day}"

    def element_ids(self, event):
        if event is None:
            return []
        ids = [event["id"]]
        if event.get("type") == "series":
            until = datetime.date(2030, 1, 1)
            ids += [self.turn_id(event, d.isoformat()) for d in occurrence_days(event["rule"], until)]
        return ids

    def base_element(self, event, start, end, element_id):
        zone = event.get("zone", "UTC")
        all_day = bool(event.get("all_day", False))
        element = {"id": element_id, "@odata.etag": self.etag_of(event), "isAllDay": all_day,
                   "originalStartTimeZone": event.get("zone_label", zone),
                   "originalEndTimeZone": event.get("zone_label", zone),
                   "isOrganizer": True, "attendees": [],
                   "organizer": {"emailAddress": {"name": "User", "address": self.account}}}
        if all_day:
            element["start"] = graph_time(start)
            element["end"] = graph_time(end)
        else:
            element["start"] = graph_time(to_utc(start, zone))
            element["end"] = graph_time(to_utc(end, zone))
        return element

    def etag_of(self, event):
        return f"W/\"v{event.get('version', 1)}\""

    def texts(self, element, event, change):
        element["subject"] = change.get("subject", event.get("subject", ""))
        element["location"] = {"displayName": change.get("location", event.get("location", ""))}
        element["body"] = {"contentType": "text", "content": "a" * int(event.get("body_size", 0))}
        element.update(event.get("fields", {}))
        element.update(change.get("fields", {}))

    def single_element(self, event):
        element = self.base_element(event, local(event["start"]), local(event["end"]), event["id"])
        element["type"] = "singleInstance"
        element["iCalUId"] = "uid-" + event["id"]
        self.texts(element, event, {})
        return element

    def master_element(self, event):
        element = self.base_element(event, local(event["start"]), local(event["end"]), event["id"])
        element["type"] = "seriesMaster"
        element["iCalUId"] = "uid-" + event["id"]
        element["recurrence"] = event["rule"]
        self.texts(element, event, {})
        return element

    def turn_element(self, event, day, texts=False):
        start = local(event["start"])
        length = local(event["end"]) - start
        original = datetime.datetime.combine(datetime.date.fromisoformat(day), start.time())
        change = event.get("changes", {}).get(day)
        begin = original
        finish = original + length
        if change:
            begin = local(change.get("start", original.isoformat()))
            finish = local(change.get("end", (begin + length).isoformat()))
        element = self.base_element(event, begin, finish, self.turn_id(event, day))
        element["seriesMasterId"] = event["id"]
        if "transactionId" in event.get("fields", {}):
            element["transactionId"] = event["fields"]["transactionId"]
        if event.get("all_day", False):
            element["originalStart"] = stamp(original)
        else:
            element["originalStart"] = stamp(to_utc(original, event.get("zone", "UTC")))
        # A view tells an unchanged turn's time only; asked for, it has its texts.
        if change:
            element["type"] = "exception"
            self.texts(element, event, change)
        else:
            element["type"] = "occurrence"
            if texts:
                self.texts(element, event, {})
        return element

    def view(self, calendar_id, window, masters):
        """The elements of a calendar's view, in a fixed order."""
        first, until = window
        out = []
        for event in sorted(self.events.values(), key=lambda e: e["id"]):
            if event["calendar"] != calendar_id:
                continue
            if event.get("type") != "series":
                if local(event["start"]) < until and local(event["end"]) > first:
                    out.append(self.single_element(event))
                continue
            turns = []
            for day in occurrence_days(event["rule"], until.date()):
                text = day.isoformat()
                if text in event.get("cancelled", []) or datetime.datetime.combine(day, datetime.time()) < first:
                    continue
                turns.append(self.turn_element(event, text))
            if masters and turns:
                out.append(self.master_element(event))
            out.extend(turns)
        return out

    def calendar_of(self, path):
        if path.startswith("/v1.0/me/calendarView"):
            for entry in self.calendars:
                if entry.get("isDefaultCalendar"):
                    return entry["id"]
            return None
        match = re.match(r"^/v1\.0/me/calendars/([^/]+)/calendarView", path)
        if match:
            wanted = urllib.parse.unquote(match.group(1))
            for entry in self.calendars:
                if entry["id"] == wanted:
                    return wanted
        return None

    def page_of(self, req):
        size = 100
        found = re.search(r"odata\.maxpagesize=(\d+)", req["headers"].get("prefer", ""))
        if found:
            size = int(found.group(1))
        if "$top" in req["query"]:
            size = min(size, int(req["query"]["$top"][0]))
        if self.page:
            size = min(size, self.page)
        return size

    def link(self, req, query):
        return f"https://127.0.0.1:{req['port']}{req['path']}?{query}"

    def snapshot_page(self, req, snapshot, position):
        items, last = self.snapshots[snapshot]
        size = self.page_of(req)
        out = {"value": items[position:position + size]}
        if position + size < len(items):
            out["@odata.nextLink"] = self.link(req, f"$skiptoken={self.generation}.{snapshot}.{position + size}")
        else:
            out["@odata.deltaLink"] = self.link(req, f"$deltatoken={last}")
        return reply(200, out)

    def known(self, element_id):
        head = element_id.split(".o.")[0]
        event = self.events.get(head)
        series = event is not None and event.get("type") == "series"
        return not (element_id == head and series and not self.master_in_delta)

    def delta(self, req, calendar_id):
        query = req["query"]
        if "$skiptoken" in query:
            generation, snapshot, position = query["$skiptoken"][0].split(".")
            if int(generation) != self.generation or int(snapshot) not in self.snapshots:
                return error_reply(410, "syncStateNotFound")
            return self.snapshot_page(req, int(snapshot), int(position))
        if "$deltatoken" in query:
            generation, since, start, end = query["$deltatoken"][0].split(".")
            if int(generation) != self.generation:
                return error_reply(410, "syncStateNotFound")
            window = (datetime.datetime.strptime(start, "%Y%m%d"), datetime.datetime.strptime(end, "%Y%m%d"))
            current = {e["id"]: e for e in self.view(calendar_id, window, self.master_in_delta)}
            changed = []
            for number, owner, ids in self.log:
                if number > int(since) and owner == calendar_id:
                    changed += [i for i in ids if i not in changed]
            items = []
            for element_id in changed:
                if element_id in current:
                    items.append(current[element_id])
                elif self.known(element_id):
                    items.append({"id": element_id, "@removed": {"reason": "deleted"}})
            last = f"{self.generation}.{self.sequence}.{start}.{end}"
        else:
            first = datetime.datetime.strptime(query["startDateTime"][0], "%Y-%m-%dT%H:%M:%SZ")
            until = datetime.datetime.strptime(query["endDateTime"][0], "%Y-%m-%dT%H:%M:%SZ")
            items = self.view(calendar_id, (first, until), self.master_in_delta)
            last = f"{self.generation}.{self.sequence}.{first:%Y%m%d}.{until:%Y%m%d}"
        self.snapshot_count += 1
        self.snapshots[self.snapshot_count] = (items, last)
        return self.snapshot_page(req, self.snapshot_count, 0)

    def whole(self, req, calendar_id):
        query = req["query"]
        first = datetime.datetime.strptime(query["startDateTime"][0], "%Y-%m-%dT%H:%M:%SZ")
        until = datetime.datetime.strptime(query["endDateTime"][0], "%Y-%m-%dT%H:%M:%SZ")
        items = self.view(calendar_id, (first, until), False)
        size = self.page_of(req)
        skip = int(query.get("$skip", ["0"])[0])
        out = {"value": items[skip:skip + size]}
        if skip + size < len(items):
            kept = [(k, v[0]) for k, v in query.items() if k != "$skip"]
            out["@odata.nextLink"] = self.link(req, urllib.parse.urlencode(kept + [("$skip", str(skip + size))], safe="$:"))
        return reply(200, out)

    def days_of(self, event):
        """The days the rule of a series gives, removed ones too."""
        return [d.isoformat() for d in occurrence_days(event["rule"], datetime.date(2030, 6, 1))]

    def told_day(self, day):
        """A removed day as the master names it."""
        return (datetime.date.fromisoformat(day) + datetime.timedelta(days=self.cancelled_shift)).isoformat()

    def turn_of(self, wanted):
        """The series and day of a turn's id; None when there is no such turn."""
        if ".o." not in wanted:
            return None
        series_id, day = wanted.split(".o.", 1)
        event = self.events.get(series_id)
        if event is None or event.get("type") != "series":
            return None
        if day in event.get("cancelled", []) or day not in self.days_of(event):
            return None
        return event, day

    def selected(self, req, element):
        """The members of an element that $select names; id and tag always."""
        names = req["query"].get("$select", [""])[0]
        if not names:
            return element
        kept = names.split(",") + ["id", "@odata.etag"]
        return {key: value for key, value in element.items() if key in kept}

    def one_event(self, req, wanted):
        self.answer_shows(wanted)
        turn = self.turn_of(wanted)
        if turn:
            event, day = turn
            out = reply(200, self.selected(req, self.turn_element(event, day, True)))
        else:
            event, day = self.events.get(wanted), None
            if event is None:
                return error_reply(404, "ErrorItemNotFound")
            element = self.element_of(event)
            if "cancelledOccurrences" in req["query"].get("$select", [""])[0]:
                element["cancelledOccurrences"] = [f"OID.{wanted}.{self.told_day(d)}"
                                                   for d in event.get("cancelled", [])]
            if req["query"].get("$expand") == ["exceptionOccurrences"]:
                element["exceptionOccurrences"] = [self.turn_element(event, d)
                                                   for d in sorted(event.get("changes", {}))
                                                   if d not in event.get("cancelled", [])]
                return reply(200, self.selected(req, element))
            out = reply(200, self.selected(req, element))
        meddle = self.meddle
        if meddle and meddle["id"] == wanted and meddle.get("times", 1) != 0:
            meddle["times"] = meddle.get("times", 1) - 1
            values = dict(meddle["set"])
            for key, value in values.items():
                if isinstance(value, str) and "#" in value:
                    values[key] = value.replace("#", str(event.get("version", 1)))
            if day is None:
                self.set_fields(event, values)
            else:
                event.setdefault("changes", {}).setdefault(day, {}).update(values)
                event["version"] = event.get("version", 1) + 1
                self.note(event["calendar"], [wanted])
        return out

    def instances(self, req, series_id):
        """The turns of a series that are within the window now."""
        event = self.events.get(series_id)
        if event is None:
            return error_reply(404, "ErrorItemNotFound")
        if event.get("type") != "series":
            return error_reply(400, "ErrorItemNotRecurring")
        query = req["query"]
        first = datetime.datetime.strptime(query["startDateTime"][0], "%Y-%m-%dT%H:%M:%SZ")
        until = datetime.datetime.strptime(query["endDateTime"][0], "%Y-%m-%dT%H:%M:%SZ")
        items = []
        for day in self.days_of(event):
            if day in event.get("cancelled", []):
                continue
            element = self.turn_element(event, day, True)
            start = local(element["start"]["dateTime"][:19])
            end = local(element["end"]["dateTime"][:19])
            if start < until and end > first:
                items.append(element)
        size = self.page_of(req)
        skip = int(query.get("$skip", ["0"])[0])
        out = {"value": items[skip:skip + size]}
        if skip + size < len(items):
            kept = [(k, v[0]) for k, v in query.items() if k != "$skip"]
            out["@odata.nextLink"] = self.link(req, urllib.parse.urlencode(kept + [("$skip", str(skip + size))], safe="$:"))
        return reply(200, out)

    def answer_shows(self, wanted):
        """Counts one read of an answer waiting to be told."""
        event = self.events.get(wanted.split(".o.")[0])
        if event is None:
            return
        waiting = event.get("waiting", {}).get(wanted)
        if waiting is None:
            return
        if waiting["left"] > 0:
            waiting["left"] -= 1
            return
        del event["waiting"][wanted]
        self.set_response(event, waiting["day"], waiting["response"])
        self.note(event["calendar"], [wanted])

    def set_response(self, event, day, response):
        value = {"response": response, "time": "2027-01-01T00:00:00Z"}
        if day is None:
            event.setdefault("fields", {})["responseStatus"] = value
        else:
            change = event.setdefault("changes", {}).setdefault(day, {})
            change.setdefault("fields", {})["responseStatus"] = value
        event["version"] = event.get("version", 1) + 1

    def answer(self, req, wanted, how):
        """An invitation answered; the organizer is told when asked to."""
        if not req["headers"].get("content-type", "").startswith("application/json"):
            return error_reply(415, "unsupportedMediaType")
        turn = self.turn_of(wanted)
        event, day = turn if turn else (self.events.get(wanted), None)
        if event is None:
            return error_reply(404, "ErrorItemNotFound")
        if event.get("fields", {}).get("isOrganizer", True):
            return error_reply(400, "ErrorInvalidRequest")
        body = json.loads(req["body"].decode("utf-8"))
        send = body.get("sendResponse")
        if not isinstance(send, bool):
            return error_reply(400, "ErrorInvalidRequest")
        response = {"accept": "accepted", "tentativelyAccept": "tentativelyAccepted", "decline": "declined"}[how]
        self.answers.append({"id": wanted, "how": how, "send": send})
        if send:
            self.mails["answer"] = self.mails.get("answer", 0) + 1
        if how == "decline" and self.decline_removes:
            if day is None:
                del self.events[wanted]
                self.note(event["calendar"], self.element_ids(event))
            else:
                event.setdefault("cancelled", []).append(day)
                event["version"] = event.get("version", 1) + 1
                self.note(event["calendar"], [wanted])
        elif self.answer_delay > 0:
            event.setdefault("waiting", {})[wanted] = {"left": self.answer_delay, "day": day, "response": response}
        else:
            self.set_response(event, day, response)
            self.note(event["calendar"], [wanted])
        return (202, {}, b"")

    def lines(self):
        """The events the service holds, one "title|start in UTC" a turn."""
        first = datetime.datetime(2027, 1, 1)
        until = datetime.datetime(2027, 4, 1)
        out = []
        for event in self.events.values():
            if event.get("type") != "series":
                elements = [self.single_element(event)]
            else:
                elements = [self.turn_element(event, d, True) for d in self.days_of(event)
                            if d not in event.get("cancelled", [])]
            for element in elements:
                start = local(element["start"]["dateTime"][:19])
                if first <= start < until:
                    out.append(f"{element.get('subject', '')}|{start:%m-%dT%H:%M}")
        return sorted(out, key=lambda line: (line.split("|")[1], line))

    def match_fails(self, req, event):
        given = req["headers"].get("if-match")
        return not self.ignore_match and given is not None and given != self.etag_of(event)

    def tell_others(self, event, how, day=None):
        attendees = event.get("fields", {}).get("attendees", [])
        if day is None:
            for change in event.get("changes", {}).values():
                attendees = attendees + change.get("fields", {}).get("attendees", [])
        else:
            attendees = event.get("changes", {}).get(day, {}).get("fields", {}).get("attendees", attendees)
        others = [a for a in attendees if a.get("emailAddress", {}).get("address") != self.account]
        if others:
            self.mails[how] = self.mails.get(how, 0) + len(others)

    def patch(self, req, wanted):
        """A change of an event: only the members the body names."""
        if not req["headers"].get("content-type", "").startswith("application/json"):
            return error_reply(415, "unsupportedMediaType")
        turn = self.turn_of(wanted)
        if turn:
            return self.patch_turn(req, wanted, *turn)
        event = self.events.get(wanted)
        if event is None:
            return error_reply(404, "ErrorItemNotFound")
        if self.match_fails(req, event):
            return error_reply(412, "ErrorIrresolvableConflict")
        if self.patch_error:
            return error_reply(400, self.patch_error)
        body = json.loads(req["body"].decode("utf-8"))
        old = self.element_ids(event)
        rule = body.get("recurrence", event.get("rule"))
        start = body.get("start", {}).get("dateTime", event["start"])
        if "recurrence" in body and rule and "start" in body and rule["range"]["startDate"] != start[:10]:
            return error_reply(400, "ErrorRecurrenceStart")
        if "start" in body:
            zone = ZONES.get(body["start"].get("timeZone"))
            if zone is None:
                return error_reply(400, "ErrorTimeZone")
            event["zone"] = zone
            event["zone_label"] = body["start"]["timeZone"]
            event["start"] = body["start"]["dateTime"]
            event["end"] = body["end"]["dateTime"]
        if "isAllDay" in body:
            event["all_day"] = bool(body["isAllDay"])
        if "subject" in body:
            event["subject"] = body["subject"]
        if "location" in body:
            event["location"] = body["location"].get("displayName", "")
        for key in ("body", "isReminderOn", "reminderMinutesBeforeStart"):
            if key in body:
                event.setdefault("fields", {})[key] = body[key]
        if "recurrence" in body:
            if body["recurrence"] is None:
                event.pop("rule", None)
                event["type"] = "single"
            else:
                event["rule"] = body["recurrence"]
                event["type"] = "series"
        event["version"] = event.get("version", 1) + 1
        self.patches.append({"id": wanted, "body": body, "match": req["headers"].get("if-match")})
        self.tell_others(event, "patch")
        self.note(event["calendar"], old + self.element_ids(event))
        return reply(200, self.element_of(event))

    def patch_turn(self, req, wanted, event, day):
        """A change of one turn: it becomes a changed turn of its series."""
        if self.match_fails(req, event):
            return error_reply(412, "ErrorIrresolvableConflict")
        if self.patch_error:
            return error_reply(400, self.patch_error)
        body = json.loads(req["body"].decode("utf-8"))
        change = json.loads(json.dumps(event.get("changes", {}).get(day, {})))
        zone = event.get("zone", "UTC")
        if "start" in body:
            given = ZONES.get(body["start"].get("timeZone"))
            if given is None:
                return error_reply(400, "ErrorTimeZone")
            for side in ("start", "end"):
                clock = local(body[side]["dateTime"])
                if not event.get("all_day", False):
                    moment = clock.replace(tzinfo=zoneinfo.ZoneInfo(given))
                    clock = moment.astimezone(zoneinfo.ZoneInfo(zone)).replace(tzinfo=None)
                change[side] = clock.isoformat()
            moved = change["start"][:10]
            days = [d for d in self.days_of(event) if d not in event.get("cancelled", [])]
            at = days.index(day)
            for other, ahead in ((at - 1, False), (at + 1, True)):
                if other < 0 or other >= len(days):
                    continue
                there = event.get("changes", {}).get(days[other], {}).get("start", days[other])[:10]
                if (ahead and moved >= there) or (not ahead and moved <= there):
                    return error_reply(400, "ErrorOccurrenceCrossingBoundary")
        if "subject" in body:
            change["subject"] = body["subject"]
        if "location" in body:
            change["location"] = body["location"].get("displayName", "")
        for key in ("body", "isReminderOn", "reminderMinutesBeforeStart"):
            if key in body:
                change.setdefault("fields", {})[key] = body[key]
        event.setdefault("changes", {})[day] = change
        event["version"] = event.get("version", 1) + 1
        self.patches.append({"id": wanted, "body": body, "match": req["headers"].get("if-match")})
        self.tell_others(event, "patch", day)
        self.note(event["calendar"], [wanted])
        return reply(200, self.turn_element(event, day))

    def remove(self, req, wanted):
        turn = self.turn_of(wanted)
        if turn:
            event, day = turn
            if self.match_fails(req, event):
                return error_reply(412, "ErrorIrresolvableConflict")
            self.removals.append(wanted)
            self.tell_others(event, "delete", day)
            event.setdefault("cancelled", []).append(day)
            event.get("changes", {}).pop(day, None)
            event["version"] = event.get("version", 1) + 1
            self.note(event["calendar"], [wanted])
            return (204, {}, b"")
        event = self.events.get(wanted)
        if event is None:
            return error_reply(404, "ErrorItemNotFound")
        if self.match_fails(req, event):
            return error_reply(412, "ErrorIrresolvableConflict")
        self.removals.append(wanted)
        self.tell_others(event, "delete")
        del self.events[wanted]
        self.note(event["calendar"], self.element_ids(event))
        return (204, {}, b"")

    def create(self, req, calendar_id):
        """A new event of a calendar, from the body of a request."""
        if not req["headers"].get("content-type", "").startswith("application/json"):
            return error_reply(415, "unsupportedMediaType")
        if not any(entry["id"] == calendar_id for entry in self.calendars):
            return error_reply(404, "ErrorItemNotFound")
        body = json.loads(req["body"].decode("utf-8"))
        start = body["start"]
        end = body["end"]
        zone = ZONES.get(start.get("timeZone"))
        if zone is None or end.get("timeZone") not in ZONES:
            return error_reply(400, "ErrorTimeZone")
        rule = body.get("recurrence")
        if rule and rule["range"]["startDate"] != start["dateTime"][:10]:
            return error_reply(400, "ErrorRecurrenceStart")
        self.bodies.append(body)
        if body.get("attendees"):
            self.mails["create"] = self.mails.get("create", 0) + len(body["attendees"])
        mark = body.get("transactionId")
        if mark in self.marks and self.repeat != "forget":
            self.duplicates += 1
            if self.repeat == "conflict":
                return error_reply(409, "ErrorIrresolvableConflict")
            return reply(201, self.element_of(self.events[self.marks[mark]]))
        self.created += 1
        fields = {"body": body.get("body", {"contentType": "text", "content": ""})}
        for key in ("transactionId", "isReminderOn", "reminderMinutesBeforeStart"):
            if key in body:
                fields[key] = body[key]
        event = {"id": f"AAMkNew{self.created}", "calendar": calendar_id,
                 "type": "series" if rule else "single", "subject": body.get("subject", ""),
                 "location": body.get("location", {}).get("displayName", ""), "zone": zone,
                 "zone_label": start["timeZone"], "start": start["dateTime"], "end": end["dateTime"],
                 "all_day": bool(body.get("isAllDay", False)), "fields": fields}
        if rule:
            event["rule"] = rule
        self.events[event["id"]] = event
        if mark:
            self.marks[mark] = event["id"]
        self.note(calendar_id, self.element_ids(event))
        return reply(201, self.element_of(event))

    def element_of(self, event):
        if event.get("type") == "series":
            return self.master_element(event)
        return self.single_element(event)

    def list_calendars(self, req):
        port = req["port"]
        query = req["query"]
        start = int(query.get("$skiptoken", ["0"])[0])
        entries = self.calendars[start:start + self.page_size]
        end = start + len(entries)
        out = {"value": entries}
        if end < len(self.calendars):
            token = urllib.parse.quote(str(end))
            out["@odata.nextLink"] = f"https://127.0.0.1:{port}/v1.0/me/calendars?$top=100&$skiptoken={token}"
        forced = req.get("do", {}).get("next_link")
        if forced:
            out["@odata.nextLink"] = forced
        return reply(200, out)

    def handle(self, req):
        path = req["path"]
        if not path.startswith("/v1.0/me/"):
            return None
        if 'IdType="ImmutableId"' not in req["headers"].get("prefer", ""):
            return error_reply(400, "badPrefer")
        made = re.match(r"^/v1\.0/me/calendars/([^/]+)/events$", path)
        if req["method"] == "POST" and made:
            with self.lock:
                return self.create(req, urllib.parse.unquote(made.group(1)))
        listed = re.match(r"^/v1\.0/me/events/([^/]+)/instances$", path)
        if listed and req["method"] == "GET":
            with self.lock:
                return self.instances(req, urllib.parse.unquote(listed.group(1)))
        answered = re.match(r"^/v1\.0/me/events/([^/]+)/(accept|tentativelyAccept|decline)$", path)
        if answered and req["method"] == "POST":
            with self.lock:
                return self.answer(req, urllib.parse.unquote(answered.group(1)), answered.group(2))
        single = re.match(r"^/v1\.0/me/events/([^/]+)$", path)
        if single and req["method"] in ("PATCH", "DELETE"):
            with self.lock:
                if req["method"] == "PATCH":
                    return self.patch(req, urllib.parse.unquote(single.group(1)))
                return self.remove(req, urllib.parse.unquote(single.group(1)))
        if req["method"] != "GET":
            return error_reply(501, "notSupported")
        with self.lock:
            if path == "/v1.0/me/calendars":
                return self.list_calendars(req)
            if single:
                return self.one_event(req, urllib.parse.unquote(single.group(1)))
            calendar_id = self.calendar_of(path)
            if calendar_id is None:
                return error_reply(404, "ErrorItemNotFound")
            if path.endswith("/calendarView/delta"):
                if calendar_id in self.no_delta:
                    return error_reply(404, "ResourceNotFound")
                return self.delta(req, calendar_id)
            if path.endswith("/calendarView"):
                return self.whole(req, calendar_id)
        return None


STORE = CalendarStore()


def init(data):
    STORE.load(data)


def change(payload):
    STORE.change(payload)


def handle(req):
    return STORE.handle(req)


def get_stats():
    with STORE.lock:
        return {"created": STORE.created, "duplicate_creates": STORE.duplicates}


def get_data():
    with STORE.lock:
        return {"bodies": STORE.bodies, "mails": STORE.mails, "patches": STORE.patches,
                "removals": STORE.removals, "answers": STORE.answers, "events": STORE.events,
                "lines": STORE.lines()}
