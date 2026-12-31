#!/usr/bin/python3
# A fake of Google Calendar for tests/online-fake/server.py: the calendar list
# and the events of one calendar, whole from a start day or as the changes
# since a sync token, in pages.  As the service does, it refuses a sync token
# together with a start day, and another set of parameters on a following page.
# A series is told as its master, a changed or removed turn as an element of
# its own; removing a master tells the master alone and forgets its turns.
#
# Data: {"calendars":[calendarList entries], "events":{"calendar id":[events]},
# "page": N, "list_page": N, "late_min": true}.  "late_min" says whether a
# change of an event that ended before the start day is told.  An event with
# "fill": N is answered with a description of N letters.  The change ops are
# "event_put" {"calendar","event"}, "event_remove" {"calendar","id"},
# "calendar_put" {"calendar"}, "calendar_remove" {"id"}, "expire_marks",
# "set" {"key","value"} for "drop_list_items" (a page number of the list that
# is answered without its items) and "drop_token" (the last page of events
# has no sync token), and "forget_requests".  get_data gives what each request
# asked: its kind and whether it had a sync token, a page token, a start day,
# and its page size.
#
# The writing side: GET of one event, POST (insert with the sender's id),
# PATCH and DELETE, each with sendUpdates and, for PATCH and DELETE,
# If-Match.  Data "etags": true gives every event a new entity tag at each
# change; "move_keeps_gone": true keeps the removed turns of a series whose
# start moves.  "after_get" is a list of {"calendar","id","patch"}: after
# each reading of that event one is applied, as somebody else's change.  The
# change ops "event_patch" {"calendar","id","patch"} and "event_erase"
# {"calendar","id"} change and forget an event.  get_data also gives each
# write (op, id, sendUpdates, body, status), the mails sent, the events and
# "lines", the turns of January to March 2027 as "title|MM-DDTHH:MM" of UTC.
#
# The turns of a series are those its rule gives on the clock of its zone
# (DAILY and WEEKLY, with INTERVAL, BYDAY, COUNT, UNTIL, EXDATE and RDATE),
# named "<series id>_<original start in UTC>" or "_<day>".  "instances" lists
# them, by originalStart when asked, with the removed ones when showDeleted is
# true; GET, PATCH and DELETE of a turn's id work on the turn, which becomes
# an exception at its first change.  The events list with iCalUID gives the
# series and its exceptions.  A PATCH with attendeesOmitted changes only the
# rows it names (an address nobody has is refused); without it the list of
# the people is replaced.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import datetime
import json
import threading
import urllib.parse
import zoneinfo

JSON_HEADERS = {"Content-Type": "application/json; charset=utf-8"}
WEEKDAYS = ["MO", "TU", "WE", "TH", "FR", "SA", "SU"]
UTC = datetime.timezone.utc
PREFIX = "/calendar/v3/"


def reply(status, value):
    return (status, dict(JSON_HEADERS), json.dumps(value, separators=(",", ":")).encode("utf-8"))


def google_error(status, reason):
    return reply(status, {"error": {"code": status, "message": reason,
                                    "errors": [{"reason": reason, "message": reason}]}})


def merge(event, patch):
    """Lays a PATCH body on an event: objects member by member, null removes."""
    for key, value in patch.items():
        if value is None:
            event.pop(key, None)
        elif isinstance(value, dict) and isinstance(event.get(key), dict):
            merge(event[key], value)
        else:
            event[key] = json.loads(json.dumps(value))


def instant(node):
    """The instant an event's start or end names, or None."""
    if not node:
        return None
    if "date" in node:
        day = datetime.date.fromisoformat(node["date"])
        return datetime.datetime(day.year, day.month, day.day, tzinfo=UTC)
    if "dateTime" in node:
        value = datetime.datetime.fromisoformat(node["dateTime"].replace("Z", "+00:00"))
        if value.tzinfo is None:
            value = value.replace(tzinfo=UTC)
        return value
    return None


def is_single(event):
    return "recurrence" not in event and "recurringEventId" not in event


def zone_of(event):
    """The zone a series repeats in."""
    return zoneinfo.ZoneInfo(event.get("start", {}).get("timeZone") or "UTC")


def rule_parts(line):
    return dict(part.split("=", 1) for part in line.split(":", 1)[1].split(";") if "=" in part)


def clock_of(text, zone):
    """A date, or the instant of a time of a repetition line."""
    if "T" not in text:
        return datetime.datetime.strptime(text, "%Y%m%d").date()
    if text.endswith("Z"):
        return datetime.datetime.strptime(text, "%Y%m%dT%H%M%SZ").replace(tzinfo=UTC)
    return datetime.datetime.strptime(text, "%Y%m%dT%H%M%S").replace(tzinfo=zone).astimezone(UTC)


def listed_days(master, name, zone):
    """The days of the EXDATE or RDATE lines of a series."""
    found = []
    for line in master.get("recurrence", []):
        if not line.startswith(name):
            continue
        head, values = line.split(":", 1)
        line_zone = zone
        for part in head.split(";")[1:]:
            if part.startswith("TZID="):
                line_zone = zoneinfo.ZoneInfo(part[5:])
        found.extend(clock_of(value, line_zone) for value in values.split(","))
    return found


def rule_dates(parts, first):
    """The days a rule gives from the first one, without its end."""
    interval = int(parts.get("INTERVAL", "1"))
    if parts.get("FREQ") == "DAILY":
        day = first
        while True:
            yield day
            day += datetime.timedelta(days=interval)
    wanted = sorted(WEEKDAYS.index(d) for d in parts.get("BYDAY", WEEKDAYS[first.weekday()]).split(","))
    week = first - datetime.timedelta(days=first.weekday())
    while True:
        for weekday in wanted:
            day = week + datetime.timedelta(days=weekday)
            if day >= first:
                yield day
        week += datetime.timedelta(weeks=interval)


def occurrences(master):
    """The original starts of a series: dates, or instants of UTC."""
    start = master.get("start", {})
    all_day = "date" in start
    zone = zone_of(master)
    if all_day:
        first = datetime.date.fromisoformat(start["date"])
        wall = None
    else:
        local = instant(start).astimezone(zone)
        first = local.date()
        wall = local.time()

    def at(day):
        if all_day:
            return day
        return datetime.datetime.combine(day, wall, zone).astimezone(UTC)

    found = []
    for line in master.get("recurrence", []):
        if not line.startswith("RRULE"):
            continue
        parts = rule_parts(line)
        count = int(parts.get("COUNT", "400"))
        until = clock_of(parts["UNTIL"], zone) if "UNTIL" in parts else None
        for day in rule_dates(parts, first):
            when = at(day)
            if count <= 0 or len(found) >= 400:
                break
            if until is not None:
                if all_day and when > until:
                    break
                if not all_day and when > (until if isinstance(until, datetime.datetime) else
                                           datetime.datetime.combine(until, datetime.time(23, 59, 59), zone)):
                    break
            found.append(when)
            count -= 1
    found.extend(listed_days(master, "RDATE", zone))
    gone = set(listed_days(master, "EXDATE", zone))
    return sorted(set(when for when in found if when not in gone))


def suffix_of(when):
    if isinstance(when, datetime.datetime):
        return when.strftime("%Y%m%dT%H%M%SZ")
    return when.strftime("%Y%m%d")


def moment_node(when, zone):
    if isinstance(when, datetime.datetime):
        return {"dateTime": when.astimezone(zone).isoformat(), "timeZone": str(zone)}
    return {"date": when.isoformat()}


def turn_of(master, when):
    """The turn of a series that starts at when, before any change of it."""
    zone = zone_of(master)
    turn = json.loads(json.dumps(master))
    turn.pop("recurrence", None)
    turn["id"] = master["id"] + "_" + suffix_of(when)
    turn["recurringEventId"] = master["id"]
    turn["originalStartTime"] = moment_node(when, zone)
    turn["start"] = moment_node(when, zone)
    if isinstance(when, datetime.datetime):
        length = instant(master["end"]) - instant(master["start"])
        turn["end"] = moment_node(when + length, zone)
    else:
        length = datetime.date.fromisoformat(master["end"]["date"]) - datetime.date.fromisoformat(master["start"]["date"])
        turn["end"] = moment_node(when + length, zone)
    if "etag" in master:
        turn["etag"] = '"' + master["etag"].strip('"') + "-" + suffix_of(when) + '"'
    return turn


def ended_before(event, least):
    """Whether an event that happens once ended at or before the least instant."""
    if least is None or not is_single(event):
        return False
    end = instant(event.get("end"))
    return end is not None and end <= least


class GoogleStore:
    def __init__(self):
        self.lock = threading.Lock()
        self.calendars = []
        self.events = {}
        self.page = 250
        self.list_page = 250
        self.late_min = True
        self.generation = 1
        self.sequence = 0
        self.log = []
        self.snapshots = {}
        self.snapshot_count = 0
        self.drop_list_items = 0
        self.drop_token = False
        self.requests = []
        self.etags = False
        self.etag_count = 0
        self.move_keeps_gone = False
        self.after_get = []
        self.writes = []
        self.mails = []
        self.created = 0
        self.duplicate_creates = 0

    def load(self, data):
        self.calendars = [dict(c) for c in data.get("calendars", [])]
        self.events = {}
        for calendar_id, events in data.get("events", {}).items():
            self.events[calendar_id] = {e["id"]: dict(e) for e in events}
        for calendar in self.calendars:
            self.events.setdefault(calendar["id"], {})
        self.page = int(data.get("page", 250))
        self.list_page = int(data.get("list_page", 250))
        self.late_min = bool(data.get("late_min", True))
        self.generation += 1
        self.sequence = 0
        self.log = []
        self.snapshots = {}
        self.drop_list_items = 0
        self.drop_token = False
        self.requests = []
        self.etags = bool(data.get("etags", False))
        self.move_keeps_gone = bool(data.get("move_keeps_gone", False))
        self.after_get = list(data.get("after_get", []))
        self.writes = []
        self.mails = []
        self.created = 0
        self.duplicate_creates = 0
        for events in self.events.values():
            for event in events.values():
                self.tag(event)

    def tag(self, event):
        """Gives an event a new entity tag, when the data asks for tags."""
        if not self.etags:
            return
        self.etag_count += 1
        event["etag"] = f'"e{self.etag_count}"'

    def note(self, calendar_id, event_id):
        self.sequence += 1
        self.log.append((self.sequence, calendar_id, event_id))

    def change(self, payload):
        op = payload.get("op")
        with self.lock:
            if op == "load":
                self.load(payload.get("data", {}))
            elif op == "event_put":
                event = dict(payload["event"])
                self.tag(event)
                self.events.setdefault(payload["calendar"], {})[event["id"]] = event
                self.note(payload["calendar"], event["id"])
            elif op == "event_remove":
                self.remove(payload["calendar"], payload["id"])
            elif op == "event_patch":
                self.patch_stored(payload["calendar"], payload["id"], payload["patch"])
            elif op == "event_erase":
                self.events.get(payload["calendar"], {}).pop(payload["id"], None)
            elif op == "calendar_put":
                entry = dict(payload["calendar"])
                self.events.setdefault(entry["id"], {})
                for index, old in enumerate(self.calendars):
                    if old["id"] == entry["id"]:
                        self.calendars[index] = entry
                        return
                self.calendars.append(entry)
            elif op == "calendar_remove":
                self.calendars = [c for c in self.calendars if c["id"] != payload["id"]]
                self.events.pop(payload["id"], None)
            elif op == "expire_marks":
                self.generation += 1
                self.snapshots = {}
            elif op == "set":
                setattr(self, payload["key"], payload["value"])
            elif op == "forget_requests":
                self.requests = []

    def remove(self, calendar_id, event_id):
        events = self.events.get(calendar_id, {})
        old = self.lookup(calendar_id, event_id)
        if old is None:
            return
        gone = {"id": event_id, "status": "cancelled"}
        if "recurringEventId" in old:
            gone["recurringEventId"] = old["recurringEventId"]
            gone["originalStartTime"] = old.get("originalStartTime")
        else:
            for other_id in [k for k, v in events.items() if v.get("recurringEventId") == event_id]:
                del events[other_id]
        events[event_id] = gone
        self.note(calendar_id, event_id)

    def patch_stored(self, calendar_id, event_id, patch):
        event = self.lookup(calendar_id, event_id)
        if event is None:
            return
        self.events[calendar_id][event_id] = event
        merge(event, patch)
        self.tag(event)
        self.note(calendar_id, event_id)

    def record(self, op, event_id, updates, match, body, status):
        self.writes.append({"op": op, "id": event_id, "updates": updates, "match": match,
                            "body": body, "status": status})

    def mail(self, event, updates):
        if updates != "all":
            return
        others = [a for a in event.get("attendees", []) if not a.get("self")]
        if others:
            self.mails.append(len(others))

    def lookup(self, calendar_id, event_id):
        """An event, or a turn of a series that no change has made an exception of."""
        events = self.events.get(calendar_id, {})
        event = events.get(event_id)
        if event is not None or "_" not in event_id:
            return event
        series_id, suffix = event_id.rsplit("_", 1)
        master = events.get(series_id)
        if master is None or "recurrence" not in master or master.get("status") == "cancelled":
            return None
        for when in occurrences(master):
            if suffix_of(when) == suffix:
                return turn_of(master, when)
        return None

    def lines(self):
        """The turns of January to March 2027, each with its title and start."""
        low = datetime.datetime(2027, 1, 1, tzinfo=UTC)
        high = datetime.datetime(2027, 4, 1, tzinfo=UTC)
        shown = []
        for events in self.events.values():
            for event_id, event in events.items():
                if event.get("status") == "cancelled" or "recurringEventId" in event:
                    continue
                if "recurrence" not in event:
                    shown.append(event)
                    continue
                for when in occurrences(event):
                    turn = events.get(event_id + "_" + suffix_of(when)) or turn_of(event, when)
                    if turn.get("status") != "cancelled":
                        shown.append(turn)
        found = []
        for event in shown:
            start = instant(event.get("start"))
            if start is not None and low <= start < high:
                found.append(f"{event.get('summary', '')}|{start.astimezone(UTC):%m-%dT%H:%M}")
        return found

    def get_event(self, calendar_id, event_id):
        event = self.lookup(calendar_id, event_id)
        if event is None:
            return google_error(404, "notFound")
        answer = reply(200, event)
        for index, step in enumerate(self.after_get):
            if step["calendar"] == calendar_id and step["id"] == event_id:
                del self.after_get[index]
                self.patch_stored(calendar_id, event_id, step["patch"])
                break
        return answer

    def insert(self, calendar_id, updates, body):
        if calendar_id not in self.events:
            return google_error(404, "notFound")
        if updates is None:
            return google_error(400, "required")
        event_id = body.get("id", "")
        allowed = "0123456789abcdefghijklmnopqrstuv"
        if not 5 <= len(event_id) <= 1024 or any(c not in allowed for c in event_id):
            return google_error(400, "invalid")
        if event_id in self.events[calendar_id]:
            self.duplicate_creates += 1
            return google_error(409, "duplicate")
        if "start" not in body or "end" not in body:
            return google_error(400, "required")
        lines = body.get("recurrence", [])
        if lines and "dateTime" in body["start"] and "timeZone" not in body["start"]:
            return google_error(400, "required")
        if any(line.startswith("DTSTART") for line in lines):
            return google_error(400, "invalid")
        event = json.loads(json.dumps(body))
        event.setdefault("status", "confirmed")
        event.setdefault("reminders", {"useDefault": True})
        event["iCalUID"] = event_id + "@google.com"
        event["organizer"] = {"email": calendar_id, "self": True}
        self.tag(event)
        self.events[calendar_id][event_id] = event
        self.created += 1
        self.note(calendar_id, event_id)
        return reply(200, event)

    def patch(self, calendar_id, event_id, updates, match, body):
        event = self.lookup(calendar_id, event_id)
        if event is None:
            return google_error(404, "notFound")
        if updates is None:
            return google_error(400, "required")
        if match is not None and match != event.get("etag"):
            return google_error(412, "conditionNotMet")
        organizer = event.get("organizer", {})
        if organizer and not organizer.get("self") and not event.get("guestsCanModify"):
            if any(key not in ("attendees", "attendeesOmitted", "reminders") for key in body):
                return google_error(403, "forbiddenForNonOrganizer")
        made = json.loads(json.dumps(event))
        answered = body.get("attendeesOmitted", False)
        if answered:
            for row in body.get("attendees", []):
                named = [a for a in made.get("attendees", []) if a.get("email") == row.get("email")]
                if not named:
                    return google_error(400, "invalid")
                named[0].update(row)
            merge(made, {k: v for k, v in body.items() if k not in ("attendees", "attendeesOmitted")})
        else:
            merge(made, body)
        for side in ("start", "end"):
            node = made.get(side, {})
            if ("date" in node) == ("dateTime" in node):
                return google_error(400, "invalid")
        reminders = made.get("reminders", {})
        overrides = reminders.get("overrides", [])
        if len(overrides) > 5 or (reminders.get("useDefault") and overrides):
            return google_error(400, "invalid")
        moved = "recurrence" in event and instant(event.get("start")) != instant(made.get("start"))
        self.tag(made)
        self.events[calendar_id][event_id] = made
        self.note(calendar_id, event_id)
        if moved and not self.move_keeps_gone:
            events = self.events[calendar_id]
            for other in [k for k, v in events.items()
                          if v.get("recurringEventId") == event_id and v.get("status") == "cancelled"]:
                del events[other]
        if answered:
            if updates == "all" and not organizer.get("self"):
                self.mails.append(1)
        else:
            self.mail(made, updates)
        return reply(200, made)

    def delete(self, calendar_id, event_id, updates, match):
        event = self.lookup(calendar_id, event_id)
        if event is None:
            return google_error(404, "notFound")
        if updates is None:
            return google_error(400, "required")
        if event.get("status") == "cancelled":
            return google_error(410, "deleted")
        if match is not None and match != event.get("etag"):
            return google_error(412, "conditionNotMet")
        self.mail(event, updates)
        self.remove(calendar_id, event_id)
        return (204, {}, b"")

    def write(self, request, parts, query):
        calendar_id = urllib.parse.unquote(parts[1])
        updates = query.get("sendUpdates")
        match = request["headers"].get("if-match")
        body = None
        if request["method"] != "DELETE":
            try:
                body = json.loads(request["body"].decode("utf-8"))
            except ValueError:
                return google_error(400, "parseError")
        if request["method"] == "POST" and len(parts) == 3:
            answer = self.insert(calendar_id, updates, body)
            self.record("insert", body.get("id"), updates, match, body, answer[0])
            return answer
        event_id = urllib.parse.unquote(parts[3]) if len(parts) == 4 else None
        if request["method"] == "PATCH" and event_id is not None:
            answer = self.patch(calendar_id, event_id, updates, match, body)
            self.record("patch", event_id, updates, match, body, answer[0])
            return answer
        if request["method"] == "DELETE" and event_id is not None:
            answer = self.delete(calendar_id, event_id, updates, match)
            self.record("delete", event_id, updates, match, None, answer[0])
            return answer
        return None

    def instances(self, calendar_id, series_id, query):
        master = self.events.get(calendar_id, {}).get(series_id)
        if master is None:
            return google_error(404, "notFound")
        if master.get("status") == "cancelled":
            return google_error(410, "deleted")
        wanted = query.get("originalStart")
        if wanted is not None:
            if "T" in wanted:
                wanted = datetime.datetime.fromisoformat(wanted.replace("Z", "+00:00"))
            else:
                wanted = datetime.date.fromisoformat(wanted)
        items = []
        for when in occurrences(master) if "recurrence" in master else []:
            turn = self.lookup(calendar_id, series_id + "_" + suffix_of(when))
            if wanted is not None and wanted != when:
                continue
            if turn.get("status") == "cancelled" and query.get("showDeleted") != "true":
                continue
            items.append(turn)
        return reply(200, {"kind": "calendar#events", "items": items[:int(query.get("maxResults", "250"))]})

    def uid_of(self, calendar_id, event):
        master = self.events[calendar_id].get(event.get("recurringEventId", ""))
        return event.get("iCalUID", master.get("iCalUID") if master else None)

    def calendar_list(self, query):
        token = query.get("pageToken")
        start = int(token.rstrip("=").split(".")[1]) if token else 0
        size = min(self.list_page, int(query.get("maxResults", "100")))
        page = start // size + 1
        value = {"kind": "calendar#calendarList"}
        if page != self.drop_list_items:
            value["items"] = self.calendars[start:start + size]
        if start + size < len(self.calendars):
            value["nextPageToken"] = f"c.{start + size}="
        return reply(200, value)

    def sync_token(self, sequence, least):
        stamp = int(least.timestamp()) if least is not None else 0
        return f"s.{self.generation}.{sequence}.{stamp}="

    def first_items(self, calendar_id, least):
        return [e for e in self.events[calendar_id].values() if not ended_before(e, least)]

    def changed_items(self, calendar_id, since, least):
        ids = []
        for sequence, changed_calendar, event_id in self.log:
            if sequence > since and changed_calendar == calendar_id:
                if event_id in ids:
                    ids.remove(event_id)
                ids.append(event_id)
        items = [self.events[calendar_id][i] for i in ids if i in self.events[calendar_id]]
        if not self.late_min:
            items = [e for e in items if not ended_before(e, least)]
        return items

    def events_page(self, calendar_id, query):
        if query.get("singleEvents") != "false" or query.get("showDeleted") != "true":
            return google_error(400, "invalid")
        sync = query.get("syncToken")
        least_text = query.get("timeMin")
        if sync is not None and (least_text is not None or "iCalUID" in query):
            return google_error(400, "invalid")
        if calendar_id not in self.events:
            return google_error(404, "notFound")
        token = query.get("pageToken")
        if token is not None:
            parts = token.rstrip("=").split(".")
            if len(parts) != 4 or int(parts[1]) != self.generation or int(parts[2]) not in self.snapshots:
                return google_error(410, "fullSyncRequired")
            snapshot = self.snapshots[int(parts[2])]
            start = int(parts[3])
            number = int(parts[2])
            if snapshot["calendar"] != calendar_id or snapshot["sync"] != sync or snapshot["least"] != least_text \
                    or snapshot["uid"] != query.get("iCalUID"):
                return google_error(400, "invalid")
        else:
            if sync is not None:
                parts = sync.rstrip("=").split(".")
                if len(parts) != 4 or int(parts[1]) != self.generation:
                    return google_error(410, "fullSyncRequired")
                least = datetime.datetime.fromtimestamp(int(parts[3]), UTC) if int(parts[3]) else None
                items = self.changed_items(calendar_id, int(parts[2]), least)
            else:
                least = None
                if least_text is not None:
                    least = datetime.datetime.fromisoformat(least_text.replace("Z", "+00:00"))
                items = self.first_items(calendar_id, least)
            if "iCalUID" in query:
                items = [e for e in items if self.uid_of(calendar_id, e) == query["iCalUID"]]
            self.snapshot_count += 1
            number = self.snapshot_count
            snapshot = {"calendar": calendar_id, "sync": sync, "least": least_text, "uid": query.get("iCalUID"),
                        "items": [json.loads(json.dumps(e)) for e in items],
                        "token": self.sync_token(self.sequence, least)}
            self.snapshots[number] = snapshot
            start = 0
        size = min(self.page, int(query.get("maxResults", "250")))
        shown = []
        for event in snapshot["items"][start:start + size]:
            event = dict(event)
            fill = event.pop("fill", 0)
            if fill:
                event["description"] = "x" * fill
            shown.append(event)
        value = {"kind": "calendar#events", "items": shown}
        if start + size < len(snapshot["items"]):
            value["nextPageToken"] = f"p.{self.generation}.{number}.{start + size}="
        elif not self.drop_token:
            value["nextSyncToken"] = snapshot["token"]
        return reply(200, value)

    def handle(self, request):
        path = request["path"]
        if not path.startswith(PREFIX):
            return None
        parts = path[len(PREFIX):].split("/")
        query = {k: v[0] for k, v in request["query"].items()}
        events = len(parts) in (3, 4) and parts[0] == "calendars" and parts[2] == "events"
        turns = len(parts) == 5 and parts[0] == "calendars" and parts[2] == "events" and parts[4] == "instances"
        with self.lock:
            if request["method"] != "GET":
                return self.write(request, parts, query) if events else None
            if turns:
                self.requests.append({"kind": "instances"})
                return self.instances(urllib.parse.unquote(parts[1]), urllib.parse.unquote(parts[3]), query)
            if events and len(parts) == 4:
                self.requests.append({"kind": "event"})
                return self.get_event(urllib.parse.unquote(parts[1]), urllib.parse.unquote(parts[3]))
            if parts == ["users", "me", "calendarList"]:
                self.requests.append({"kind": "list", "max": int(query.get("maxResults", "0"))})
                return self.calendar_list(query)
            if len(parts) == 3 and parts[0] == "calendars" and parts[2] == "events":
                self.requests.append({"kind": "events", "sync": "syncToken" in query,
                                      "page": "pageToken" in query, "min": "timeMin" in query,
                                      "max": int(query.get("maxResults", "0"))})
                return self.events_page(urllib.parse.unquote(parts[1]), query)
        return None


store = GoogleStore()


def init(data):
    with store.lock:
        store.load(data)


def change(payload):
    store.change(payload)


def handle(request):
    return store.handle(request)


def get_stats():
    with store.lock:
        return {"created": store.created, "duplicate_creates": store.duplicate_creates}


def get_data():
    with store.lock:
        return {"requests": list(store.requests), "writes": list(store.writes),
                "mails": list(store.mails), "events": json.loads(json.dumps(store.events)),
                "lines": store.lines()}
