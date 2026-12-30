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
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

import datetime
import json
import threading
import urllib.parse

JSON_HEADERS = {"Content-Type": "application/json; charset=utf-8"}
UTC = datetime.timezone.utc
PREFIX = "/calendar/v3/"


def reply(status, value):
    return (status, dict(JSON_HEADERS), json.dumps(value, separators=(",", ":")).encode("utf-8"))


def google_error(status, reason):
    return reply(status, {"error": {"code": status, "message": reason,
                                    "errors": [{"reason": reason, "message": reason}]}})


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
                self.events.setdefault(payload["calendar"], {})[event["id"]] = event
                self.note(payload["calendar"], event["id"])
            elif op == "event_remove":
                self.remove(payload["calendar"], payload["id"])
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
        old = events.get(event_id)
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
        if sync is not None and least_text is not None:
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
            if snapshot["calendar"] != calendar_id or snapshot["sync"] != sync or snapshot["least"] != least_text:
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
            self.snapshot_count += 1
            number = self.snapshot_count
            snapshot = {"calendar": calendar_id, "sync": sync, "least": least_text,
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
        if request["method"] != "GET" or not path.startswith(PREFIX):
            return None
        parts = path[len(PREFIX):].split("/")
        query = {k: v[0] for k, v in request["query"].items()}
        with self.lock:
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


def get_data():
    with store.lock:
        return {"requests": list(store.requests)}
