# Calendar

This document describes the architecture of Calendar: its standalone core
library (`userland/desktop/calendar/core/`, prefix `ce_`), its local and
synchronized event models, and the boundaries between the desktop application
and its background synchronization daemon.

## Scope

Calendar manages local iCalendar files under `~/Documents/Calendar`,
repeating events, time zones, alarms, and bidirectional synchronization with
external calendar services.  The core modules under
`userland/desktop/calendar/core/` carry no dependency on `libkeiland`,
graphics, TLS, networking, or threads beyond standard C library primitives,
so the desktop application, the synchronization daemon, and host tests share
the same time-zone, iCalendar, recurrence, and event logic.

Preserving user data is the primary invariant: unrecognized iCalendar
properties and components remain byte-identical across edits, and events or
time zones outside supported limits are never silently rewritten.

## Files

`userland/desktop/calendar/core/sources.mk` defines `CALENDAR_CORE_SOURCES`
for direct inclusion by programs that use the core; the core is not installed
as a public system library.

- `userland/desktop/calendar/core/zone.h`, `zone.c`: time-zone lookup,
  wall-clock and UTC conversions, system time-zone tracking, custom
  `VTIMEZONE` observance expansion, and `VTIMEZONE` component generation.
- `userland/desktop/calendar/core/zone-table.h`, `zone-data.c`: private copy
  of the C library's generated time-zone tables (`src/libc/timezone-data.c`)
  with its eight table symbols renamed from `__libc_tz_*` to `ce_tz_*`.
- `userland/desktop/calendar/core/windows-zones.h`, `windows-zones.c`,
  `gen-windows-zones.py`: generated bidirectional lookup tables between
  Windows time-zone names and IANA names from Unicode CLDR 48
  `common/supplemental/windowsZones.xml`.
- `userland/desktop/calendar/core/alarm.h`, `alarm.c`: which alarms of the
  events are due, what was told, and the words of the notifications.
- `userland/desktop/calendar/core/record.h`, `record.c`: the records of
  accounts' calendars, the names used in the keys of an account's table, and
  bounded access to JSON fields.  They need the JSON part of `libonline`, so
  `sources.mk` lists them apart, in `CALENDAR_CORE_JSON_SOURCES`.
- `userland/desktop/calendar/core/item.h`, `item.c`: the records of accounts'
  events, read into and written from a `ce_event`; listed with `record.c`.
- `userland/desktop/calendar/core/item-group.c`: `ce_items_group`, which puts
  the records of one series together into a `ce_group`; listed with
  `record.c`.

## Time zones

### Built-in table and symbol isolation

The C library exposes `TZ`-based `localtime_r` and `mktime`, but does not
provide per-zone handles (`tzalloc` / `localtime_rz`).  Rather than widening
the C library's public ABI, `zone-data.c` includes `zone-table.h` (which
remaps the eight `__libc_tz_*` identifiers to `ce_tz_*` before including
`src/libc/timezone-internal.h`) and then includes `src/libc/timezone-data.c`
directly.  This duplicates roughly 8 KiB of read-only table data into each
program that links the core, keeping the C library interface unchanged while
guaranteeing identical transition data.

For instants before 1970-01-01T00:00:00Z, a table zone uses its `first_kind`
offset.  Between 1970 and `rule_from`, transitions are resolved by binary
search over `ce_tz_instant`.  From `rule_from` onward, the zone's POSIX TZ
rule string is evaluated, supporting `<...>` quoted abbreviations, `Mm.w.d`,
`Jn`, and `n` date forms, and transition times from `-167` to `+167` hours
(including `24:00` rules such as `Africa/Cairo`'s `M10.5.4/24`).

### Name lookup and Windows mappings

Lookup follows a fixed order:

1. Built-in IANA names (`ce_zone_named`), matched ASCII case-insensitively.
   `UTC`, `Etc/UTC`, `GMT`, and `Z` resolve directly to the static UTC handle.
   A `TZID` beginning with `/` (such as `/example.org/2020/Asia/Tokyo`) is
   matched by checking its trailing three slash-separated segments and then
   its trailing two segments against the built-in table.
2. Windows time-zone names (`ce_zone_of_windows`), mapped through the
   territory `001` rows of `windows-zones.c` to a primary IANA name and then
   resolved through `ce_zone_named`.  Rows whose IANA target is not yet in
   the C library table are kept in `windows-zones.c` so `ce_zone_windows`
   works for all CLDR zones and future table additions take effect
   automatically.
3. Reverse mapping (`ce_zone_windows`) looks up the IANA name across all
   CLDR territories first; if absent (for example `Asia/Kolkata`, `UTC`,
   `Japan`, or `US/Pacific`), it resolves the name in the built-in table and
   retries every sibling alias sharing the same zone index (such as
   `Asia/Calcutta` for `Asia/Kolkata`).

`windows-zones.c` is generated solely by `gen-windows-zones.py` from CLDR 48
`windowsZones.xml` (Unicode License V3) and must not be edited by hand.  The
source XML is not committed to the repository.

### Wall-clock conversion rules

`ce_zone_instant` samples the offsets active two days before, at, and two
days after the wall-clock reading (yielding at most three distinct offsets),
computes candidate UTC instants, and verifies each with `ce_zone_clock`:

- One verified candidate returns that instant with `CE_CLOCK_ONCE`.
- Zero verified candidates (a spring-forward gap) returns the instant computed
  with the pre-change offset and `CE_CLOCK_SKIPPED`, following RFC 5545
  section 3.3.5.
- Two verified candidates (a fall-back overlap) returns the earlier instant
  and `CE_CLOCK_TWICE`, also following RFC 5545 section 3.3.5.

`ce_time_valid` enforces Gregorian calendar dates in years 1 through 9999 and
rejects leap second 60.

### System time zone

`ce_zone_system` resolves the host time zone in the same order as the C
library's `tzset`: `TZ` when set (empty `TZ` means UTC; a leading `:` selects
a zone name; a string beginning with a POSIX zone abbreviation and offset is
a POSIX rule), and otherwise the validated first line of `/etc/timezone` (UTC
when missing or invalid).  When the resolved value is a POSIX rule or a name
not present in the built-in table, `ce_zone_system` returns an unnamed handle
(`ce_zone_name` returns `""`) whose conversions delegate to `localtime_r`.
`ce_zone_system_again` re-checks `TZ` and `/etc/timezone` and reports when
the active selection has changed.  Calendar's window asks it once a second at
most, and not while an event is edited or dragged, whose times are of the
zone so far; when the zone changed, the files are read again and the
accounts' events are worked out again (`cal_model_zone`).

### Custom `VTIMEZONE` zones and generation

`ce_zone_new` builds a caller-owned zone from at most 64 `STANDARD`/`DAYLIGHT`
observances with at most 512 explicit `RDATE` entries per observance,
expanding transitions across 1970 through 2100.  Accepted `RRULE` values are
limited to `FREQ=YEARLY` with optional `INTERVAL=1`, optional `COUNT` or UTC
`UNTIL` (mutually exclusive), one `BYMONTH`, and one of three day forms: a
single numbered `BYDAY`, a single `BYMONTHDAY`, or seven consecutive same-sign
`BYMONTHDAY` values paired with an unnumbered `BYDAY`.  Unsupported rules
return `EINVAL`; count ceilings return `EMSGSIZE`.

The initial offset at `1970-01-01T00:00:00Z` is the `to` offset of the latest
onset strictly before 1970 across all observances (including `DTSTART`,
`RDATE`, and yearly rule recurrences starting from historical dates such as
1601).  If no onset precedes 1970, the `to` offset of the first `STANDARD`
observance is used, or the `from` offset of the first observance when no
`STANDARD` exists.

`ce_zone_component` serializes any named zone into a CRLF-terminated
`VTIMEZONE` component folded at 75 octets (without splitting UTF-8
sequences):

1. A baseline observance at `DTSTART:19700101T000000` carrying the offset in
   effect at `from`.
2. Table transitions strictly after `from`, grouped by
   `(STANDARD/DAYLIGHT, from_offset, to_offset)` into one observance per
   tuple (`DTSTART` for the first onset, folded `RDATE` for the rest, each
   written in the `from_offset` clock).
3. Past `rule_from`, two `RRULE` observances when both POSIX rules use the
   `Mm.w.d` form with `0 <= time < 24:00:00`.  Any other POSIX DST rule
   (`Jn`, `n`, negative times, or times at or past `24:00:00` such as
   `Africa/Cairo`'s `M10.5.4/24`, which crosses month boundaries on five-Thursday
   Octobers) is expanded into `RDATE` transitions through the end of 2100 in
   the same tuple groups instead of emitting an approximate `RRULE`.

## Repeating events

### Rules

`userland/desktop/calendar/core/recur.[ch]` reads one `RRULE` value into a
`ce_rule`, writes it back in a fixed order (`FREQ`, `UNTIL` or `COUNT`,
`INTERVAL`, `WKST`, `BYMONTH`, `BYWEEKNO`, `BYYEARDAY`, `BYMONTHDAY`,
`BYDAY`, `BYSETPOS`, defaults left out), and lists the turns of a series over a
range.

`FREQ` of `DAILY`, `WEEKLY`, `MONTHLY` and `YEARLY` is understood, with all
the date parts.  Anything else marks the rule *strange*: hourly and finer
frequencies, `BYHOUR`, `BYMINUTE` or `BYSECOND` that differ from the start,
unknown parts, repeated parts, values out of range, and combinations RFC 5545
forbids.  A series with one strange rule shows only `DTSTART` and its `RDATE`
turns and reports `CE_PARTLY_STRANGE`; its rule text is never rewritten.

The turns are the union of `DTSTART`, the rules (at most four), and `RDATE`,
given once each in time order, minus the excluded names (`EXDATE` and the
changed turns).  `DTSTART` is always the first turn and counts as one for
`COUNT`.  A date that does not exist (the 31st of a short month) is skipped,
and so is a time the zone's clock jumps over; neither counts.  A time that
happens twice is the earlier one.

A turn is named by its clock in the series' zone (`20261229T100000`, or
`20261229` for an all-day series).  The turn before a named turn and the number
of turns before it are counted over the whole series, including removed and
changed turns.

`UNTIL` is inclusive: an all-day series compares dates only; a timed series
with a date `UNTIL` runs to the end of that day, with a local time it compares
the series' clock, and with a `Z` time it compares moments.

One call examines at most 200,000 days and gives at most 10,000 turns, and
reports `CE_PARTLY_LIMIT` when it stops early.  A rule without `COUNT` starts
two periods before the range, on its own interval.

### Events and series

`event.[ch]` holds one series, or one event, as a `ce_group`: the master, its
rules and their texts, the added dates, the removed turns' names, and the
changed turns.  Groups are never changed in place; a change or removal gives a
new group.

There are three reaches:

- **One turn**: a changed turn (a copy of the master standing at the turn) is
  made and edited, or the turn's name is removed.
- **This and later**: the old series gets an `UNTIL` at the turn before; a new
  series with a new `UID` starts at the named turn (`COUNT` is reduced by the
  turns before it) and is then changed as a whole.  From the first turn on
  this is the same as all.  Series with other people, with two or more rules,
  with a strange rule, in an unknown zone, or parted at a turn that only an
  `RDATE` gives are refused (`ENOTSUP`); removal of later turns is not.
- **All**: the start moves as far as the opened turn moved; `UNTIL`, added and
  removed dates, the names of changed turns and the changed turns left at
  their own time move with it.  A rule's single weekday, month day or month
  follows a moved day, and an `UNTIL` of a monthly or yearly rule moves to the
  last turn of the same period.  A changed turn keeps what it made its own.

A service may spread a series itself (`spread`): the group then holds its
turns, in the order given, and what is listed is those turns and the changed
turns, never a walk of the rules, also when no turn is left.  A turn is named
only if it is among these, even if a rule would give it.  Changing one turn
makes a changed turn from it, with the master's notes, and takes it from the
turns; removing one takes it from the turns and adds its name to the removed
ones.  A change of all to the title, place or alarms is given to every turn
(the notes and people stay with the master).  A change of all to the time or
the rule throws the turns away, and the series is counted by its rules until
the service spreads it again.  This and later leaves the old series its turns
before the named one; the new series has none and is counted by its rules.
With no rule that could be read, one turn can be changed or removed and all
can be changed or removed, but a change of all to the time or the rule, and
this and later, are refused (`ENOTSUP`).

## What a change does to a file

`event-ics.c` reads the `VEVENT` and `VJOURNAL` components into groups by
`UID`, and writes a change as the difference between the group as it was read
and the group as it should be.  A component is found again by the content of
its group; a file that no longer holds what was read gives `ESTALE`.

- Only lines whose value differs are written, keeping their parameters.  Lines
  nobody reads (attachments, `X-` properties, other alarms' kinds, scheduling
  lines) keep their bytes.  An unchanged group leaves the file unchanged.
- A changed component gets `DTSTAMP` and `LAST-MODIFIED`; `SEQUENCE`, when
  present, is raised when the time or the repetition changes.
- A new changed turn is a copy of the master component with its rules taken
  out and a `RECURRENCE-ID` added.
- A newly named time zone gets its `VTIMEZONE`.
- A parted series: the later part's file is a copy of the old file with every
  other event taken out, so what the group does not hold stays in both.  The
  caller writes it (`ce_ics_split`) before changing the old file
  (`ce_ics_apply`).

## Taking back a deletion

For eight seconds after a deletion the window offers Undo (`undo.c`).

A deletion from a local file is written at once.  The store
(`cal_store_delete`, `cal_store_delete_turns`) keeps the file's bytes before
and after it, and `cal_store_undo` writes the earlier bytes back only while
the file is still as the deletion left it, or still absent (`ESTALE`
otherwise).  The copy under `.original` is left in place.  Only the last
deletion is kept, and the next change of an event forgets it.

A deletion of a whole event or series of an account is not handed to the
daemon during those seconds: the view holds the wish and the model leaves the
event out (`cal_model_conceal`), so that Undo sends nothing.  The wish is let
go when the time ends, before the next change, and when the window closes.
The window hands the feed one wish at a time, and the event stays hidden until
the feed answers.  A program that is killed first sends nothing, so the event
stays.  A deletion of one turn or of the later turns is sent at once.

## Alarms

The alarms of an event are minutes before its start (negative after it).  An
event that takes the calendar's alarms (`CE_ALARM_DEFAULT`) takes the list
given by the caller; one written as none (`X-KEILAND-ALARM:NONE`) rings
nothing; a timed event with no alarm written rings at its start, and one that
is a whole day with none written rings nothing.  A whole day starts at the
midnight of the system's zone, and its alarms are read on the clock, so that
9 o'clock stays 9 o'clock on a day the clock changes.  Declined meetings,
removed turns and hidden calendars ring nothing.

What was told is kept in `~/.local/share/keiland/calendar/` (0700): the file
`told` (0600) with `2 <until> <floor>` and one line `<moment> <hash>` for each
alarm told, the hash of the event (the one a copy was made from), the turn and
the moment; no title, UID or address is written.  `told.lock` is held while a
program looks, so that programs watching together tell each alarm once.  The
rules of one look:

- An alarm is due when its moment is within the last 24 hours, it has no mark,
  it is after the floor, and either it is after the moment already looked up
  to, or the event has not started (an event added or received after its
  alarm's moment).
- One more than 15 minutes late whose event is over is only marked.
- The first time there is no file, nothing before now is told.  A moment in
  the file that lies ahead of the clock is taken as now.
- Marks older than 25 hours are dropped when written; past 512 marks the
  oldest go and the floor rises to them.
- The notifications are given before the file is written (temporary file,
  `fsync`, rename), so that a stop in between tells twice rather than never.
  A file that cannot be written is remembered in the program.

A look gives at most 5 notifications, copies with the same title, start and
moment being one; more are summed into one.  The window of Calendar looks at
its start, at the next alarm's moment (at the latest after a minute) and after
a change, without waiting for the lock.  It looks at this computer's events
and, from the accounts' snapshot, at theirs, with each calendar's own alarms;
hidden and quiet calendars and events a deletion on the screen holds back ring
nothing.  A click on a notification opens its day;
`calendar --show=YYYY-MM-DD` opens a day, handed to the copy that runs.

While no window looks, the daemon `calendarsync` tells the alarms
(`calendarsync/alarms.c`), by the same rules and the same record, so each is
told once whichever of the two runs.  A thread of its own keeps the events of
this computer's folders (Work, Personal, Family, Study, then the other folders
by name but `Memos`, links and hidden names, as Calendar lists them) and of
every account under the daemon's directory, with the changes that wait laid
over them; an account that is no longer listed there rings nothing.  Folder
times are looked at every minute and every file's size and time every five
minutes, and only what changed is read again; the tables are read again when a
round wrote them.  Which calendar is shown or quiet is the user's choice, read
only (a folder of the user's own that no window has looked at yet stays
silent).  The thread waits to the next alarm, a minute at most; an event of
this computer added with its alarm less than a minute away is so told by the
window, or up to a minute late.

The thread offers what is due to the daemon's main thread, waking it
(`ol_daemon_tick_soon`), which posts the
notifications with the words of the desktop's language (catalog `calendar`);
only when the desktop took every one are they marked told.  One not taken in
time is offered again at once; one refused or not answered, a minute on.  A
press on a notification starts `calendar --show=` with its day, today for one
the daemon does not remember.

#### When the daemon runs without an account

The compositor starts `calendarsync` while an account is used for calendars, or
while the setting `calendar.background` (0 or 1, on at first) is 1, so that the
alarms of this computer's events are told with the window closed.  Calendar
writes it, only when the value changes, as it looks at its alarms (at its
start, after a change of the events and after a calendar is hidden or made
quiet): 1 while an alarm is to come within ten years (`ce_ring_next`), of this
computer's events or an account's, of a calendar that is shown and not quiet; a
repeating event without an end so has one to come.  The daemon writes only 0, once a look of its thread
finds no alarm to come; it then ends by the common daemon's idle rule, or the
compositor stops it, unless an account keeps it.

#### What does not synchronize

Every ten minutes, and a minute after a table changed, the thread counts for
each account the changes that wait for the user (refused, and not of a word
the queue tries again by itself).  It waits ten minutes after it starts, and
after the time jumped by more than five (the machine slept), so that the
accounts have a chance to synchronize.  The main thread adds how each account is
from the daemon's own status (it watches its control socket): the last success,
and whether it is offline, to be signed in to again, paused or leaving.
`calendarsync/trouble.c` then picks at most one thing to say:

- the number of waiting changes rose since it was last told ("Changes could not
  be synchronized"; a press starts `calendar --unsent`);
- an account has had no success for 24 hours during which it could have had one
  ("Calendar is not up to date"; a press starts `calendar`).  The day is
  counted from the last success, or from when the account came back from
  offline, sign-in or pause if that is later.

Each is said at most once a day for an account and a kind, and is recorded only
when the desktop took it.  The record, `notified` under the daemon's directory
(0600, replaced by rename), names accounts by a part of the digest of their id,
keeps the last success seen (the daemon's status knows only those since it
started), and forgets a kind once it is put right.  The lock screen shows only
that Calendar needs attention.

Host tests: `tests/calendar-alarm-host-test.sh`,
`tests/calendarsync-alarm-host-test.sh`,
`tests/calendarsync-trouble-host-test.sh`,
`tests/wayland-online-daemons-host-test.sh`.

## Synchronized calendars

The events of accounts are held by the synchronization daemon in one table per
account (`libonline/db.h`, keys of at most 512 bytes), which the application
only reads.  Both read and write the records with the functions of
`core/record.h`, so that they agree on their meaning.

### Keys

- `k/cal/<stream>` holds one calendar's record.
- `i/<stream>/<id>` holds one item of that calendar.

`<stream>` is the first 16 lowercase hexadecimal digits of the SHA-256 of the
calendar's id at the service.  `<id>` is the item's id at the service when it
is at most 200 bytes and does not start with `#`; otherwise it is `#` followed
by the 64 digits of its SHA-256, so that a key stays within its limit and a
short id cannot collide with a digest.

### Calendar records

A record is one JSON object.

| Field | Meaning | When missing | Written |
| --- | --- | --- | --- |
| `v` | Version of the record, 1. | Refused. | Always. |
| `id` | Id at the service, 1 to 2,048 bytes. | Refused. | Always. |
| `name` | Name, at most 1,024 bytes; a longer one is cut at a character's edge. | None. | When set. |
| `zone` | Time zone, at most 127 bytes. | Not told. | When set. |
| `etag` | Entity tag, at most 1,024 bytes. | None. | When set. |
| `color` | `#` and six hexadecimal digits. | No colour. | When the calendar has one. |
| `first` | 1 for the account's main calendar. | 0. | When 1. |
| `can_write` | 1 when events can be changed. | 0. | When 1. |
| `one_alarm` | 1 when an event has at most one alarm. | 0. | When 1. |
| `selected` | 1 when shown while the user has not chosen. | 1. | Always. |
| `mode` | `"delta"` when the service tells what changed, `"poll"` when all is asked. An unknown word is `"poll"`. | `"poll"`. | Always. |
| `from`, `to` | First and last day held, `YYYYMMDD`. | No limit. | When set. |
| `alarms` | The calendar's own alarms, minutes before the start, at most 10, each within 1,666,666. | None. | When there are any. |
| `absent` | Lists in a row without the calendar, at most 1,000,000. | 0. | When not 0. |
| `absent_since` | When the first of those lists was, in seconds. | 0. | When not 0. |
| `month` | Month the turns were last spread for, `YYYYMM`. | None. | When set. |
| `order` | Place in the list, at most 1,000,000. | 0. | Always. |

A value of another type or shape refuses the whole record.  A record with a
greater `v` is from a newer version: it is not read (`ENOTSUP`) and is left as
it is.  Fields not known here are ignored, and are lost when the record is
written again.  An id, `zone` or `etag` over its limit is refused when written
rather than cut, because a cut one would name something else.  The stream is
not written, because it follows from the id.

Host test: `tests/calendar-record-host-test.sh`.

### Event items

The value of `i/<stream>/<id>` is one JSON object that says nothing of the
service it came from.  `core/item.h` reads it into a `ce_item`: the `ce_event`
that every calendar shares and what the table adds to it.

| Field | Meaning | When missing | Written |
| --- | --- | --- | --- |
| `v` | Version of the record, 1. | Refused. | Always. |
| `kind` | `one` (happens once), `series` (master), `change` (changed turn), `turn` (turn the service spread, time only), `gone` (removed turn). Another word is refused. | Refused. | Always. |
| `id` | Id at the service, 1 to 2,048 bytes. | Refused. | Always. |
| `etag`, `uid` | At most 1,024 bytes each. | None. | When set. |
| `series` | Key of the master, at most 512 bytes. Read for `change`, `turn` and `gone` only. | Refused for those. | For those. |
| `original` | Name of the turn, `YYYYMMDD` or `YYYYMMDDTHHMMSS`. Read for the same kinds. | Refused for those. | For those. |
| `title`, `place` | At most 1,024 and 2,048 bytes; cut at a character's edge when written. | None. | When set. |
| `notes` | At most 65,536 bytes; cut when written, which sets `notes_cut`. | None. | When set. |
| `notes_rich`, `notes_cut` | 1 when the notes hold formatting, or are cut. | 0. | When 1. |
| `link` | At most 2,048 bytes; a longer one is left out when written, never cut. | None. | When set and short enough. |
| `start`, `end` | Times, below. `end` is not included in the event. | `start` is refused, except for `gone`; `end` is below. | Not for `gone`. |
| `rules` | `RRULE`, `RDATE`, `EXDATE` and `EXRULE` lines as in iCalendar, at most 64 of at most 128 KiB, without control characters. Read for `series` only. | None. | For `series`. |
| `partly` | 1 when the service's rule could not be put in these lines. | 0. | When 1. |
| `turns` | 1 when the turns come as items of their own (`spread` in `ce_item`). | 0. | When 1. |
| `alarm_default` | 1 when the calendar's alarms stand; `alarms` is then not read. | 0. | When the event takes them. |
| `alarms` | Minutes before the start, at most 10, each within 1,666,666. | With no `alarm_default`, the event rings nothing (`CE_ALARM_NONE`); so does an empty list. | When there are any. |
| `people` | The people of a meeting, at most 200 objects, below. | Nobody. | The first 200. |
| `people_count` | How many there are in all, at most 1,000,000; never below the number in `people`. | The number in `people`. | When above the number written. |
| `answer` | One's own answer: `none`, `yes`, `maybe`, `no`, `host`. | `none`. | When not `none`. |
| `show` | How the time shows: `busy`, `free`, `tentative`, `away`, `elsewhere`. | `busy`. | When not `busy`. |
| `private` | 1 when the event is private (`CE_PRIVATE`; not the `private` of `more`). | 0. | When 1. |
| `can` | What may be done: `change`, `when`, `notes`, `delete`, `answer`, `alarm`, `quiet`, `quiet_one`. | Nothing: the event is only looked at. | When anything may be. |
| `more` | What the event holds that the record does not: `attachments`, `online`, `categories`, `color`, `private`, `show`, `rich`, `other`. | Nothing. | When anything. |
| `tells` | Which changes the service tells the others about: `change`, `delete`, `alarm`. | None. | When any. |
| `zones` | `VTIMEZONE` components for zone names nobody knows, at most 64 KiB; may hold CR LF. | None. | When within the limit. |
| `raw` | The whole iCalendar object, at most 512 KiB; may hold CR LF. | None. | When within the limit and the record's size, below. |
| `svc` | The daemon's own part, an object, at most 64 KiB written. | None. | When set; a larger one refuses the write. |

A person is an object of `name` (at most 256 bytes, cut when written), `mail`
(at most 320 bytes; a longer one is left out and the person stays), `answer`
(as above), `part` (`must`, `may`, `room`; `must` when missing) and `self` and
`host` (0 or 1).  A set of words holds at most 64 of them.  An unknown word in
`can`, `more` or `tells` is passed over, and an unknown `show`, `answer` or
`part` takes the usual value, so that words can be added without raising `v`;
an unknown `can` word then allows nothing.

### The size of an item

A value of the table is at most 1 MiB, and a written item is at most 900 KiB.
A larger one leaves things out, level by level, until it fits:

1. The notes; `notes_cut` is set and `can` loses `notes`, so that an empty
   body is not written back over the service's.
2. All people but oneself, the host and the first 10 others (ten stay so that
   a meeting does not look like an event of oneself alone); `people_count`
   keeps the number of all.
3. `raw`, and with it `can`: an event that is written back from its whole
   object cannot be changed without it.

A record that is still too large gives `EMSGSIZE`.  A `raw` over 512 KiB is
left out at every level, with `can`.  The size is that of the written text, in
which a line break takes six bytes and a quote two.  The item given to
`ce_item_write` is not changed.

A value of another type or shape refuses the whole item, and a greater `v`
gives `ENOTSUP`.  A service's event that tells no alarm rings nothing, unlike
an event of a local file, which rings at its start.

A time is `{"t": ..., "z": ..., "u": ...}`:

- `t` is the clock of the zone, `YYYYMMDDTHHMMSS`, or the day `YYYYMMDD` of an
  event that takes the whole day.  A day has no zone, and `z` and `u` are not
  read.
- `z` is the zone's name, IANA or Windows, at most 127 bytes.  Without it the
  time is the reader's own clock.
- `u` is the moment in seconds.  In a zone known here the moment is counted
  from `t` again, so that "10 o'clock" stays 10 o'clock when the zone's rules
  change; `u` is not read.  In a zone nobody knows, `t` is a UTC clock and `u`
  holds; without `u` no moment is known.

Start and end are both days or both times.  Without `end` a day-long event
lasts that day and a timed one ends at its start.  An `end` before the start is
read as the start.

Host test: `tests/calendar-item-host-test.sh`.

### A series from its items

A service hands over the master of a series, its changed turns, its removed
turns and the turns it spread itself as separate records.  `ce_items_group`
takes the records of one series and gives the `ce_group` every part of the
calendar reads.  Gathering the records of a series out of the table is the
caller's work.

| Records | Group |
| --- | --- |
| A `one` alone | An event that happens once |
| A `series` whose `spread` is 1 | A spread group, with or without turns yet. Its turns take the title, place and so on of the master; the rules are only kept |
| Turns of a series that is not spread | Not used: they are left from an earlier spreading |
| A turn with the same name as a change or a removal | The turn is dropped |
| Two changes of one name | The first one |
| A change and a removal of one name | The removal |
| In a spread series, a day the rules remove (`EXDATE`) that a changed or spread turn names | The turn is shown; the day is not taken as removed |
| No master, one change or turn | That one alone, with nothing allowed, since its series cannot be reached |
| No master, several changes or turns; no record; a missing argument | `EINVAL` |
| No master, only removals | `ENOENT` |
| `partly`, a rule that cannot be read, `EXRULE` | `CE_PARTLY_STRANGE` |
| A series that is not spread and got no rule and no date | The master once, with nothing allowed, so that removing what looks like one event cannot remove a series |
| More than 2,000 changes, 5,000 removals or 10,000 turns | The rest is left out; `CE_PARTLY_LIMIT` |
| A zone nobody knows, defined by the record's `zones` | Listed by that definition |
| The same, not defined, not spread | The rules are dropped; the master shows at its moment |
| A master with `raw` | The title, times, rules, changes and removals come from the object; the id, version, what may be done, what a change tells and the answer come from the record |
| A `raw` that cannot be read | Built without it, with nothing allowed |

The rules of a master are not read a second way: they are put into a small
calendar text, with the record's zones, and given to the reader of files.  The
records are not changed, and the group keeps nothing of them.

Host test: `tests/calendar-item-group-host-test.sh`.

### Waiting changes

The application does not talk to a service: each operation of the user becomes
changes that wait in the account's queue (`libonline/queue.h`), made by
`core/change.h`.  The object of a change is the key of the item; a change of one
turn is of the key of its series, so that the queue keeps the order of the
changes of one series.  `base` is the etag of the item, except for a creation.

| `op` | Change | `patch` |
| --- | --- | --- |
| 1, create | A new event | `{"v":1,"stream","event":{"title","place","notes","when","rules","alarms","dates","gone"},"from","of"}`. `from` is `"copy"` for a copied event and `"split"` for a parted series, with `of` `{"key","original"}`. `dates` and `gone` are written only when there are some |
| 2, change | The event or the whole series | `{"v":1,"set","was","tell"}`, with only the fields that came out different; `{"v":1,"part":1,"cut","set":{"rules"},"was":{"rules"},"tell"}` cuts a series short |
| 3, change one | One turn | `{"v":1,"original","set","was","tell"}` |
| 4, delete | The event or the series | `{"v":1,"was":{"title","start"},"tell"}` |
| 5, delete one | One turn | `{"v":1,"original","tell"}` |
| 6, answer | The invitation | `{"v":1,"original","answer","tell"}`; `original` only for one turn, `answer` `yes`, `maybe` or `no` |

`rules` holds only the `RRULE` lines.  The added and removed days of a new
series are `dates` and `gone`: names of days of the clock of the series
(`20270128T100000`, whole days `20270128`), read in the zone of `when`, in time
order.  Only a series with a rule has them.  A service that cannot hold added
days (Microsoft) refuses a creation with `dates` with the word `rule`; the cut
of the old series is sent only after the creation, so a refusal leaves the old
series whole.  Removed days are deleted once the series is created.  `cut` names the first turn that is no
longer in the series.  `tell` is 1 only when the user agreed that the others
are told.  New objects are `i/<stream>/new-<uuid>` with the uuid of the change.

A series the service removed and the user makes anew is created with the
`dates` and `gone` that the series itself holds, and with the removed turns that
are records of their own; its turns changed on their own are not in it.

"This and later" from a later turn parts the series into two changes, to be
stored in this order: the creation of the new series, waiting (`after`) for the
last change of the old key, and then the cut of the old series, waiting for the
creation and marked with `part`.  Stopping between them leaves turns twice and
never loses them.  From the first turn on it is a change or removal of the
whole series.  The added and removed days from the cut on go to the new series.
Turns changed on their own from the cut on do not: they become as the others
again, and their number is given (`lost`) so that the user is asked first.

An edit in which nothing differs makes no change.  It is refused when the event
does not allow a word it needs (`EACCES`: `change` for title and place,
`notes`, `when` for times and rule, `alarm`, `delete`, `answer`; `when` also to
cut a series, `delete` too when the cut removes it all), when a series that
would be parted holds other people or cut notes, when the rules would change in
a series with more than one rule, when added days alone would have to stop
repeating (`ENOTSUP`), and when a patch would pass 64 KiB (`EMSGSIZE`).

Two changes of one key that have not been sent are joined into one
(`core/join.h`) for three pairs only: a change into a creation (the `event`
takes the values of `set`; not when it has `dates` or `gone` and `set` has
`when` or `rules`, which would leave the days where they were), two changes,
and two changes of the same turn.  In
the last two, `set` takes the later values and `was` keeps the earlier ones (a
field the earlier change did not have in `was` but did in `set` stays without
one).  A value that comes back to the old one leaves both `set` and `was`
(`when` and `rules` only together, when both are back), and the change stays
even when nothing is left.  `tell` is the larger of the two and `base` the
earlier one's.  Changes that wait for another (`after`), that cut a series
(`part`, `cut`), a removal, an answer, a change that may have got through
already (`unsure`) and a result over 64 KiB are not joined.

Host test: `tests/calendar-join-host-test.sh`.

Host test: `tests/calendar-change-host-test.sh`.

### What is shown while a change waits

The table holds only what the service has.  What is shown is the series of the
items with the waiting changes of its key laid over it in the order of the
queue (`core/overlay.h`), with one mark for the series: `CE_WAITING` for a
change that is not sent, `CE_REFUSED` for one that could not be sent.

For two changes of a parted series, "This and later" from 19 January:

| Time | Old series | New series |
| --- | --- | --- |
| Just stored | The turns before the cut, waiting | From the 19th, waiting |
| The creation is refused, the cut waits | The same, waiting | The same, refused |
| The creation is thrown away, the cut is blocked with `needs` | All of it again, the 19th on too, refused | None |
| Only the creation got through | The turns before the cut, waiting | The new item as it is |

| `op` | Waiting | Refused (blocked) |
| --- | --- | --- |
| create | Made from `event`, with the days of `dates` and `gone`, when there is no series; else nothing (it has arrived) | The same |
| change | `set` on the whole series; with `cut`, no turn from that name on | The same; a cut with `part` blocked with `needs` is not applied |
| change one | `set` on the turn `original` | The same |
| delete | Nothing is shown | Shown as it is |
| delete one | The turn goes | Shown as it is |
| answer | One's own answer changes | Shown as it is |

| Case | Result |
| --- | --- |
| No change | A copy of the series, no mark |
| A change that no longer fits (the turn is gone, `EDOM`, a broken patch, `dates` or `gone` that are no list of names of the start's kind, over 5000 of either, or on an event that happens once) | That one is left out, marked, and the next is applied |
| No series, and the first change is not a creation | Marked, nothing shown |
| Changes after a removal | Still nothing shown, marked |
| The times of a series with removed, added or changed turns | They move with it; removed turns stay removed |
| The times or rule of a spread series | Spread by its rule here |

A time is moved from the start the series has to the start in the change, not
from the change's old value, so that a change the service already has is not
moved twice.  A new event may be changed again before it arrives.

Host test: `tests/calendar-overlay-host-test.sh`.

### Waiting changes against the service

A change that waits to be sent holds the new values of the fields it changes,
`set`, and the values they had when it was made, `was`, each an object keyed by
the field.  `core/compare.h` compares it with the event as the service has it
now.  The fields, their values and when two values mean the same:

| Field | Value | The same when |
| --- | --- | --- |
| `title`, `place` | A string; `""` for none. | The bytes are, without the spaces and tabs at both ends. |
| `notes` | A string; `""` for none. | The bytes are, with CR LF read as LF and without the spaces and tabs at the ends of lines and the empty lines at the end. |
| `when` | `{"start": time, "end": time}`, times as in an item. | Both ends are, as below. |
| `rules` | An array of the `RRULE` lines; `[]` for none. Added and removed days stay with the series. | The rules say the same, in any order, as below. |
| `alarms` | An array of minutes, or `"default"` for the calendar's own; `[]` for none. | The minutes are, in any order and without repeats. |

Text is not normalized otherwise: a service gives back the bytes it was sent.

Two times are the same when both are whole days with the same date, or both
have no zone and the same clock.  In zones known here the moment and the offset
of the zone at that moment must be equal, whatever the names are.  With a zone
nobody knows, both need the same moment and the same name.

An `RRULE` line that is understood is written the one way, its weekdays and
month days in order, after what it leaves out is filled in from the start of its
own side: the weekday of a weekly rule, the day of a monthly one, the day and
the month of a yearly one.  Other lines, and rules not understood, are the same
only byte for byte.

Each field of `set` is looked at by itself, in the order of the table:

- The event has the new value: there is nothing to send for it.  This comes
  first, so that a change that got through before its answer was lost is not
  taken for a clash.
- The event has the value of `was`: it is to be sent.
- Anything else, also a field with no value in `was`: it clashes.

`when` and `rules` changed together clash together.  One clash keeps the whole
change back (`CE_CLASH`, with the names that clash); otherwise what is to be
sent is given as `{"set", "was"}` (`CE_FREE`), and when nothing is, the change
is done (`CE_DONE`).  The other members of a change are not looked at.

Host test: `tests/calendar-compare-host-test.sh`.

### The daemon

`calendarsync` (`usr/libexec`) runs while an account is used for calendars, or
while `calendar.background` is 1 (above); the compositor starts it.  It is built on libonline's common daemon, with one row
per service: Microsoft Graph for accounts of a company or a school and for
personal ones, Google Calendar, and CalDAV for Apple accounts (iCloud).  An
account of another service shows as broken.  Google's and Apple's calendars
are only looked at (`can_write` 0).  A Microsoft
calendar the service says can be edited (`canEdit`) is written (`can_write` 1),
and Calendar puts changes for it: new events, changes and removals of an event,
a whole series or one turn, and answers to invitations are sent (below).  The
calendars of birthdays and holidays and those shared to be read only stay
looked at.  A build that only looks at the calendars refuses the changes that
still wait; they stay for the user to see.

Rounds come every 60 seconds while the account is in front, every 15 minutes
behind, and every 30 minutes on battery.  The list of calendars is read at the
start, an hour after the last time, five minutes after it while in front, and
on the round after a calendar was found missing.  A shown calendar's events
are read every round, a hidden one's at the start and once a day.

A list is taken only whole: a page that fails, is not a list or points at
another server changes nothing.  Only the first 200 calendars are kept.  The
records are written only when they change.

A calendar a list leaves out is not removed at once, because a service in
trouble can give an empty or a short list for a while.  It is removed, with
its events, only when at least two lists in a row were without it and ten
minutes have passed since the first of them; a list that has it again starts
the count over, and the count is kept in the record across restarts.  An event
with a change that still waits stays, and then so does the calendar, to be
looked at only.

Host test: `tests/calendarsync-daemon-host-test.sh`.

### What Microsoft Graph gives

`calendarsync/graph-event.c` reads one element of Graph's events or calendars
into the records above.  It uses no network and no table.

| `type` | `kind` | Read |
| --- | --- | --- |
| `singleInstance`, or none with no `seriesMasterId` | `one` | Everything |
| `seriesMaster` | `series` | Everything, the rule in `rules` and `turns` 1; a rule no line says gives no line and `partly` 1 |
| `occurrence` | `turn` | The id, the entity tag, `series`, `original`, the times, `can`, the answer and the people; the texts are the series' |
| `exception`, or another with `seriesMasterId` | `change` | Everything, `series` and `original` |
| `isCancelled` with `seriesMasterId` | `gone` | The id, the entity tag, `series` and `original` |

An element with `@removed` has nothing to read.  A cancelled `one` or `series`
is read as usual and can only be deleted.

Times arrive as clocks of UTC.  A time in a zone known here, told by
`originalStartTimeZone` (or `originalEndTimeZone`), is the clock of that zone
under its IANA name; in a zone nobody knows it is the clock of UTC under the
name as it came, with the moment, and the event is not moved.  `original` is
`originalStart` on the clock of the series.

| What may be done | When |
| --- | --- |
| `change`, `when`, `notes`, `delete`, `alarm` | The account organizes the event, or nobody else is in it |
| `answer`, `alarm`, `delete` | The account is invited |
| Without `notes` | An online meeting, or the body did not come |
| Without `when` | A zone nobody knows (of the series too), or a rule no line says |

`tells` holds `change`, `delete` and `alarm` whenever anyone but the account is
in the event.  The calendar's own right to write (`can_write`) is not put into
`can`: the reader looks at both.

A master is read with `GET /me/events/{id}` and a `$select` naming the members
of an event and `cancelledOccurrences`, which only such a request gives.  Each
entry, `OID.<id>.<YYYY-MM-DD>`, becomes the name of a removed turn in an
`EXDATE` line after the rule (`EXDATE;VALUE=DATE` for a series of whole days),
with the start's time of day, in order of time, each once, the newest 5,000.
The service does not say which zone's date it is; it is read as the date on the
series' clock, and a turn that is there wins over it.  A `PATCH` or a `DELETE`
goes to the address without `$select`.

A list of more than 200 people keeps the account and the organizer among the
first 200, and `people_count` tells how many there are.

Host test: `tests/calendarsync-graph-event-host-test.sh`.

The events of a calendar (`calendarsync/graph-read.c`) are its calendar view
from the first of this month a year ago to the end of the day before the first
of this month two years ahead, in UTC.  The view is asked as a delta, the
main calendar at `me/calendarView/delta` and another at its own address; the
pages' links are kept as the marks and followed as they are.  The scope of the
marks is `v1;<from>;<to>`, so a new month reads every calendar again, and the
events shown before stay until the new reading is whole.  A mark the service
no longer takes does the same.  The record's `from`, `to` and `month` say what
is held, written when a reading ends.

The delta gives a turn of a series with its times only, and may not give the
series itself.  The master of a turn is asked for (`me/events/<id>`) unless
this reading of the calendar has already seen it, and goes into the same page
as the turn, so no turn is ever kept without its series; a master the service
does not have takes its turns with it.  A master that a page gives is asked for
too, since a page does not name its removed turns, and so is the master of a
removed element whose record in the table is a turn of a series; a master that
is itself removed is not asked for.  A request that fails fails the whole
page, which is asked for again.  A page too large to take is asked for again
with 25 and then 5 items.

The service documents no delta for a calendar other than the main one.  A
calendar whose first delta request is refused (400, 404, 405 or 501) is read
whole from its calendar view instead, its `mode` becomes `poll`, and it is read
again every 30 minutes; what a reading does not give is removed at its end.

A round that has read events for 30 seconds stops after the page at hand and
asks for another round, which starts with the calendar not finished.

Host test: `tests/calendarsync-graph-host-test.sh`.

### What Google gives

`calendarsync/google-event.c` reads one element of Google Calendar's events or
calendar list into the records above.  It uses no network and no table.

| Element | `kind` | Read |
| --- | --- | --- |
| `status` `cancelled`, no `recurringEventId` | (removed) | Nothing; the head says so |
| `status` `cancelled` with `recurringEventId` | `gone` | The id, the entity tag, `series` and `original` |
| `recurringEventId` | `change` | Everything, `series` and `original` |
| `recurrence` | `series` | Everything, the lines in `rules`; the service spreads no turns |
| Any other | `one` | Everything |

A time comes as a date, or as a moment with an offset and an IANA zone.  The
record holds the clock of that zone, whatever the offset; a time with no zone
is the calendar's, or UTC.  A moment with no offset is read on that zone's
clock.  In a zone nobody knows the clock of UTC is kept under the name as it
came, with the moment, and the event is not moved.  A day's end is the day
after the last.  `original` is `originalStartTime` on the clock of the series.
`RRULE`, `RDATE` and `EXDATE` lines are kept, at most 64 lines and 128 KiB; an
`EXRULE` or another line is left out and sets `partly`.

| What may be done | When |
| --- | --- |
| Nothing | `eventType` other than `default` |
| `change`, `when`, `notes`, `delete`, `alarm`, `quiet`, `quiet_one` | The account organizes the event, or nobody else is in it |
| `alarm`, `delete`, `quiet`, `quiet_one`; `answer` with a row of one's own; `change`, `when`, `notes` with `guestsCanModify` | The account is invited |
| Without `change`, `when`, `notes`, `delete` | `locked` |
| Without `when` | A zone nobody knows (of the series too), or a line left out |

`tells` holds `change` and `delete` whenever anyone but the account is in the
event.  `alarm` is not in it: a change of reminders only is sent so that nobody
else is told.  The calendar's own right to write (`can_write`) is not put into
`can`: the reader looks at both.

The organizer is put in front of the attendees when none of them is marked as
the organizer, unless the list is empty or the account organizes an event with
nobody else.  A list of more than 200 people keeps the account and the
organizer among the first 200, and `people_count` tells how many are listed.
`attendeesOmitted` means there are others, but adds no number.

A calendar that only tells busy times, or that was removed from the list, is
not shown.

Host test: `tests/calendarsync-google-event-host-test.sh`.

The list of calendars (`calendarsync/google.c`) is `users/me/calendarList`,
page after page, the primary one first, at most 200.  A 403 is told apart by
its reason: `rateLimitExceeded`, `userRateLimitExceeded`, `quotaExceeded`
(here a count of requests) and `dailyLimitExceeded` are waited for, and
`forbidden` and `forbiddenForNonOrganizer` refuse the one request.  The daemon
keeps an account under 300 requests a minute.

The events of a calendar (`calendarsync/google-read.c`) are first all of them
that did not end before the first day (`timeMin`), as masters and their
changed and removed turns (`singleEvents=false`, `showDeleted=true`), then the
changes since the sync token that reading ended with.  A request with a sync
token cannot have `timeMin`, so it has none, and an event that happens once and
ended before the first day is left out, or removed when the table has it.  The
first day is the record's `from`, else the first of this month a year ago; it
stays when a month passes, and `to` is empty: there is no last day.  The scope
of the marks is `v1`.

A removed turn is kept as an item of its series (`gone`): the service need not
tell it again.  When the service says an event is gone, the items of its series
in the table and in the page go with it, as the service may not name them.
Its removed turns in the table stay while a change waits for the series, so
that making it anew leaves them out; they show nothing without their master,
and go when the calendar is next read whole or the service says again that the
series is gone.  A turn told before its master is kept and shows once the
master comes; its `original` is read on the zone of its master, of the page or
of the table, or else of its own `originalStartTime`.  A sync token the service no longer takes
(410) reads the calendar whole again, and what was shown stays until it is
read.  A page too large to take is asked for again with 50 events.

Host test: `tests/calendarsync-google-host-test.sh`.

### What is sent to Google

`calendarsync/google-json.c` makes the body of a request from a waiting
change.  It uses no network and no table.

A new event is sent with the id `kl` and the 32 hex digits of the change's
uuid, so that a creation sent twice makes one event.

| Calendar's field | What is sent |
| --- | --- |
| `title`, `place` | `summary`, `location` |
| `notes` | `description`, as it is, lines ending in LF.  Only a text with a `<` and a `>` after it is wrapped in `<span>` … `</span>`, with `&`, `<`, `>` written as `&amp;`, `&lt;`, `&gt;` and each LF as `<br>`, so that its signs are not read as decoration |
| `when` with times | `start` and `end`, both.  `dateTime` is the clock and the offset of its zone at that moment (`+00:00` on UTC), `timeZone` the IANA name; a time of no zone is read on the system's zone and told on `UTC`.  A change also sends `"date":null` |
| `when` of days | `{"date"}`, the end the day after the last.  A change also sends `"dateTime":null,"timeZone":null` |
| `alarms` `[]` | `{"useDefault":false,"overrides":[]}` and the event's `email` rows as they are |
| `alarms` of minutes | `useDefault` false, a `popup` row for each minute once, the closest first, then the `email` rows |
| `alarms` `"default"` | `{"useDefault":true,"overrides":[]}` |
| `rules` of a new event | `recurrence`: the `RRULE` lines, then one `EXDATE` line of `gone` and one `RDATE` line of `dates`; with no rule it is left out.  An `UNTIL` with a time and no mark of UTC is told on UTC (RFC 5545), read on the zone of the start or else the system's |
| `rules` taken away | `"recurrence":null` |

A series whose `when`, `rules` or cut changes, and that is still a series
afterwards, has all of `recurrence` sent again: the change's `RRULE` lines, or
the ones it has when the change carries none, then every removed and added turn
of the series as the change leaves it, on the clock of its new zone.  They are
worked out with the arithmetic that shows the change (`core/event.h`), with the
removed turns the table holds as `gone` items among them.  A line holds all of
its days once, in time order:

| Days | Line |
| --- | --- |
| Times in a zone | `EXDATE;TZID=Asia/Tokyo:20270119T100000,20270202T100000` |
| Whole days | `EXDATE;VALUE=DATE:20270119,20270202` |
| Times of no zone | `EXDATE:20270119T010000Z` |

A cut series sends `recurrence` only.  A changed turn sends its new values and
has no `recurrence`.  A change of the reminders alone is marked quiet: nobody
else needs to hear of it.

| Refused before anything is sent | Word |
| --- | --- |
| A reminder after the start or more than 40,320 minutes before it, more than five `popup` and `email` rows together, a time in a zone nobody knows | `refused` |
| A change of the times or rules of a series told in part (`partly`), or one the arithmetic cannot make | `rule` |

An answer to an invitation is `{"attendeesOmitted":true,"attendees":[…]}` with
one's own row alone (`accepted`, `tentative` or `declined`).  A turn is asked
about by its original start: the moment of UTC of its name on the series'
clock, or the day.

Host test: `tests/calendarsync-google-json-host-test.sh`.

#### The requests

`calendarsync/google-write.c` and `google-turn.c` send the changes that wait:
a new event, a change and a removal of an event, a series or one turn of it,
and an answer to an invitation.  The calendars stay looked at only (`writes` 0
in the service's row) until the writing side is whole.

| Change | Request | Id | `If-Match` | `sendUpdates` |
| --- | --- | --- | --- | --- |
| New event | `POST /calendars/{calendar}/events` | `kl` and the uuid's hex digits, in the body | | `none`: no new event has other people |
| Change | `PATCH …/events/{id}` after `GET` of it | the service's, of the record or the key | the `etag` of that `GET` | `all` when the user chose to tell the others, else `none`; `none` for a change of reminders alone |
| Removal | `DELETE …/events/{id}` after `GET` of it | as above | the `etag` of that `GET` | `all` when the user chose to tell, else `none` |

Every request that writes names `sendUpdates`: left out, the service would
mail the other people.  Somebody who came into an event after the user looked
is not mailed when the user did not choose to tell, so such a change goes
without asking again.

A new event refused because its id is used (409) was made before: it is read,
and one removed since counts as made.  The creation sends the removed days of
a series in its own body, so no removals are queued after it.  A change on an
older version (412) is read, compared and sent again.  An event the service
lets only its organizer change (403) is refused as `read_only`; the account's
other changes go on.  After a change of the times or rules of a series the
next round is started at once, for its turns.  The log names the operation,
its result and the HTTP status only.

A change and a removal of one turn, and an answer to one, carry the series'
key and the turn's original start.  The series is the table's record, or is
read from the service when the table has none; its start gives the clock the
turn is named on.  The turn is then asked for with `GET
…/events/{series}/instances?originalStart=…&showDeleted=true`, which finds it
whether it stands where the rule puts it, was moved or was removed.  The
original start is the moment of UTC of the name, or the day.

| The lookup finds | Change of the turn | Removal of the turn |
| --- | --- | --- |
| The turn | `PATCH` of its id on its own `etag`, without `recurrence` | `DELETE` of its id |
| A cancelled turn, or no series (404, 410) | Blocked as `conflict` | Done; the table is left to the next round |
| No turn at that time | Refused as `refused` | Refused as `refused` |

The record the service answers is written under the turn's own key; a removed
one is kept there as a removed turn, so that the rule does not show it again
before the next round.

An answer is a `PATCH` of the event or the turn with `attendeesOmitted` and
one's own row only, which leaves the other people as they are.  It names
`sendUpdates` `all` when the organizer is to be told, else `none`.  An answer
the service has already is not sent; the organizer's own event, and an
invitation the account has no row in, are refused as `not_invited`.  An
invitation that is gone is declined, but cannot be accepted.  A declined one
stays in the calendar, as at the service.

"This and later" parts a series in two.  The turns the service removed
meanwhile are asked for with `GET …/events?iCalUID=…&singleEvents=false&showDeleted=true`,
page after page: the series' cancelled turns from the cut on, and its excluded
times, so that the new series leaves them out too.

Host tests: `tests/calendarsync-google-write-host-test.sh`,
`tests/calendarsync-google-turn-host-test.sh` and
`tests/calendarsync-all-host-test.sh OUTDIR google`.

### What a CalDAV calendar gives

`calendarsync/caldav.c` finds the calendar home of an account with `PROPFIND`
(the principal, then the home, following up to three redirects to the
account's own host) and lists the calendars that hold events.  What was found
is kept a day in `k/home`; a home that is gone is looked for again.

`calendarsync/caldav-read.c` reads a calendar, all of it and with no span of
days: an object holds a whole series, so no range could be asked for.  A page
is the next 50 objects of one list of what changed.

| Server | The list | Nothing changed |
| --- | --- | --- |
| With `sync-collection` (RFC 6578) | the objects changed since the token; an answer cut short (507 for the collection) is asked again from the token it gives, up to 100 times | one request |
| Without it | every object's version with `PROPFIND`, against the table; only when the collection's `getctag` moved | none |

The objects of a page are read with one `calendar-multiget`; one whose answer
does not name it, or says 404, is gone, and an object without an event (a
reminder) is not kept.  An answer over 16 MiB is asked for again in parts of
10 and then 1; a single object too large is left out, at most three a page.
A page puts at most 12 MiB of records into the table and leaves the rest of
its objects to the next page.  A list that fails takes nothing away.  Only the
first 50,000 objects of a list are read.  The record's id is the last part of
the object's address, with the escapes that need none undone.

The mark of a calendar half read keeps the token the reading started from, the
token of the first list and the last address of the pages done.  A daemon that
starts again makes the list anew from the first of these and goes on after the
last.  The token written at the end is always the one of the first list: what
changed while the pages were read is read again, never missed.  A token the
server no longer takes (`valid-sync-token`) starts the calendar over.

Host tests: `tests/calendarsync-caldav-host-test.sh` (finding and listing),
`tests/calendarsync-caldav-read-host-test.sh` (events).

### What a CalDAV object gives

`calendarsync/caldav-item.c` reads one object of a CalDAV calendar, the whole
text of an iCalendar file, into one record.  It uses no network and no table.
The text is in `raw`, byte for byte, and the application reads the series out
of it with the reader of files; `event` is a copy of the master, and `rules`
are the master's `RRULE`, `RDATE`, `EXDATE` and `EXRULE` lines with their
folding undone.  The `kind` is `series` when the master has an `RRULE` or an
`RDATE`, else `one`.  A turn whose master is not in the object (an invitation
to one turn) is a record of kind `one`.

The user is every `ORGANIZER` or `ATTENDEE` whose address, without `mailto:`
and in any case, is one of the account's.  A user named only in a changed turn
is added to the master's people.  The `answer` is `host` when the user is the
organizer, else the `PARTSTAT` of the user's attendee line, and `none` when
nobody else is in the event.  Someone else in any turn is someone else in the
event.  Whether the server sends invitations and answers itself (RFC 6638) is
given by the account.

| Event | `can` | `tells` |
| --- | --- | --- |
| Nobody else | `change`, `when`, `notes`, `delete`, `alarm`, `quiet`, `quiet_one` | none |
| The user organizes, the server sends | `change`, `when`, `notes`, `delete`, `alarm` | `change`, `delete`, `alarm` |
| The user organizes, the server does not | those five, `quiet`, `quiet_one` | none |
| Invited, the server sends, and the organizer's `SCHEDULE-AGENT` is not `CLIENT` or `NONE` | `answer` (with a line of one's own), `alarm`, `delete`, `quiet` | `delete` |
| Any other invitation | `alarm`, `delete`, `quiet`, `quiet_one` | none |

An invited user may not remove one turn quietly (`quiet_one`): removing one
turn always tells the organizer of a decline.  Attendees without an organizer
are the user's own event and tell nobody.  `when` is left out for a time in a
zone that neither the system nor the object knows.

| Object | Result |
| --- | --- |
| No event, or a cancelled one (`VTODO`, `VJOURNAL`) | No record |
| Not UTF-8, not readable, a part that never ends, over 4 MiB, an event without a start | Refused |
| Two events of different `UID` | The first, without `raw` and with nothing to do; a series is `partly` |
| Over 512 KiB | No `raw`, the title, the times and the rules only, nothing to do; a series is `partly` |

Host test: `tests/calendarsync-caldav-item-host-test.sh`.

### Sending to Microsoft Graph

#### New events

A new event (`CREATE`) goes to `POST /me/calendars/{id}/events` with the
change's uuid as its `transactionId`.  The service keeps one event of two
requests with the same mark, for a time it does not say.

| Calendar's field | What is sent |
| --- | --- |
| `title` | `subject` |
| `place` | `location`, its `displayName` only |
| `notes` | `body`, as `text` |
| `when` | `start`, `end` and `isAllDay`, always together. The clock is the event's zone's, the zone its Windows name, else its own. A day runs from midnight to the next one, in the system's zone, else `UTC`. A time on the reader's own clock is the system's zone's; a moment in a zone nobody knows is told on `UTC`, and without a known moment the change is refused. |
| `alarms` | `[]`: `isReminderOn` false. Else `isReminderOn` true and `reminderMinutesBeforeStart`, the minutes closest before the start. Only reminders after the start: refused. `"default"`: neither. |
| `rules` | `recurrence` of the one `RRULE` line; none: left out of a new event, `null` when a rule is taken away. A line no pattern of the service says, or more than one, is refused. |

Added days (`dates`) are refused, as are an event copied from one with other
people or online (`of`), a calendar gone or not writable,
and a refusal of the service (`ErrorAccessDenied` is told as read only).  A
refused change stays blocked with its reason; nothing was sent.

The event the service answers is written to the table at once.  A series is
written with its turns counted from the rule, and the calendar is read again
for its turns.

A new series whose turns were removed (`gone`, a series parted at a turn) is
created with its rule alone.  Before the creation is done, the removal of each
of those turns is added to the queue (`DELETE_ONE`, `tell` 0), with a mark made
from the creation's and the turn's name, so that a creation sent again adds
each once.  Stopping in between leaves turns the user removed, never loses
one.  A removal is added only for a turn the new series' rule has (a series
told in part keeps every one): a turn it never has would only be refused.

The table may not yet hold the turns somebody removed from the old series at
the service, so the new half of a parted series (`from` `split`, with rules) asks for
them before anything is made, with
`GET /me/events/{id}?$select=id,cancelledOccurrences`.  Each entry ends in a
date, read on the old series' clock; the service does not say which zone's
date it is, so a date alone removes nothing:

- only a name from the parted turn (`of.original`) on, that the old series'
  rule has (as the table holds it, before the cut is sent), and that
  `cg_turn_find` then says is gone, is taken.  One that is there or that nobody
  knows is not.
- a turn the creation names in `gone` is checked the same way, moved back to
  the old clock: one the old series still has, or one its rule never had, is
  left out; one gone or unknown stays.
- when the old series' record is not in the table, or its rule is told in part,
  the rule is not checked.

A name moves to the new series by the clock: a time by the difference between
the two starts' clocks (so that a clock change between them does not shift it),
a day by the difference of their days, and a day that becomes a time takes the
new start's time.  When a request for the removed turns fails, nothing is
created and the change is tried again; one found after an hour is not done
until they were asked for.  A series the service has no more, a copy and an
event without rules ask nothing more.

A request whose answer did not come is sent again with the same mark for an
hour after the first time.  After that the service may have forgotten the mark,
so the event is looked for first, by the mark among the events of the calendar
around its start.  Found, the change is done; not found, nothing is sent: it is
looked for again every five minutes, and after a while the change says that it
is not known whether it arrived.  A 409 for a mark is looked up the same way;
not found, the same request goes again, and after five times the change waits
as a conflict.

| Where the sending stops | What happens next |
| --- | --- |
| Before the request (the daemon ends, the power goes) | The change waits and is sent at the next start. |
| After the request, before its answer is written | The change is unsure and is sent again with the same mark: one event. |
| The answer is cut, or a 5xx | The same, a few seconds later. |
| 401, 429, 503 | The account waits and the same change is sent after. |
| Unsure for more than an hour | Looked for first; never sent blindly. |

#### Changes and removals

A changed (`CHANGE`) or removed (`DELETE`) event is read with
`GET /me/events/{id}` just before anything is sent, and compared field by field
(`core/compare.h`).  The new values are first read the way the service tells
them back: a rule's end as the last day it allows, one reminder only, and no
`"default"` reminders.  Without this, a change that did arrive would look like
somebody else's after its answer was lost.

| What the service holds | What happens |
| --- | --- |
| Every field has its new value | Nothing is sent; the change is done. |
| Every field to send still has the old value | `PATCH` of those fields only, with `If-Match` of the version read. |
| A field has another value | The change waits as `conflict`; nothing is sent. |
| The event is gone | A change waits as `conflict` and the record is marked gone at the next round; a removal is done. |
| `412` | Read and compared again; sent again at most five times, then `conflict`. |

A series the service took a change of is read again, since the reply to the
`PATCH` does not name its removed turns.  When that fails, the reply is written
and a round is asked for.

`If-Match` is not documented for events, so the event is always read first: a
service that ignores the header only loses a change of the same field made
between the reading and the sending.

A change of the times or the rule of a series sends `start`, `end`, `isAllDay`
and `recurrence` together, `range.startDate` the new first day, and the series
is written with its turns counted from the rule until the service's turns come.
Cutting a series short ("this and later") sends `recurrence` only: the
`pattern` is the one read, byte for byte, and only the `range` is new.  The
notes of an online meeting are refused.

A removal is sent only when the event still has the title and the start it had
when it was asked for; another title or start is a `conflict`.

A change the user was not asked about (`tell` 0) is not sent when anybody else
is in any part of the event: the event, its attendees and organizer, and for a
series the turns changed on their own (`$expand=exceptionOccurrences`).  What
cannot be told counts as somebody else.

| Where a change stops | What happens next |
| --- | --- |
| Before the request | The change waits and is sent at the next start. |
| After the request, before its answer is written, or a cut answer | Read again: with the new values there, done without sending; else sent. |
| A `5xx`, `401`, `429`, `503` | Sent again after a wait, after reading again. |
| A series cut short: after the new series, before the cut | The later turns show twice, none is lost; the cut follows at the next start. |
| The new series is refused | The cut is never sent. |
| A removal: after the request | Read again: gone, done. |

#### Answers

An answer (`ANSWER`) to an invitation, to the whole event or to one turn (found
as below), is sent only after `GET /me/events/{id}`:

| What the service holds | What happens |
| --- | --- |
| The same answer | Nothing is sent; done. |
| The account organizes the event | Refused, `not_invited`. |
| No event | Declining is done and its record goes; another answer waits as `conflict`. |
| Else | `POST /me/events/{id}/accept`, `tentativelyAccept` or `decline` with `{"sendResponse":true}` (`false` only when `tell` is 0), then read back. |

The answer is done once the service takes it; a read back that fails leaves it
to the next round, and a declined event the service takes away leaves the
table.  An answer whose end is not known is read again: when the service tells
it, done; else it is sent once more, and after two sendings only watched, then
left as `unknown`.  The service does not say when it shows an answer, and every
sending reaches the organizer again.

A `409`, `412` or `404` sends it again after reading, unless the event is gone:
then declining is done and another answer waits as `conflict`.

| Where an answer stops | What happens next |
| --- | --- |
| Before the request | Sent at the next start, unless the service already tells it. |
| After the request, before its answer is written, or a cut answer | Read again: the same answer is done; else sent once more, at most twice. |
| The user sends a blocked one again | Read first; the same answer is done without sending. |

#### Every operation

| Change | Request | Sent again when the answer is lost |
| --- | --- | --- |
| New event | `POST /me/calendars/{id}/events` with `transactionId` | The same mark: one event |
| Change of an event or a series | `PATCH /me/events/{id}` with `If-Match` | Compared first |
| Change of one turn | `PATCH` of the turn's own id | Found and compared first |
| Removal | `DELETE /me/events/{id}` | Read first; gone is done |
| Removal of one turn | `DELETE` of the turn's own id | Found first; removed is done |
| Answer | `POST .../accept`, `tentativelyAccept`, `decline` | Read first; once more at most |

The host test `tests/calendarsync-all-host-test.sh` runs all of these together
from Calendar's own changes, also with the daemon killed, with a failing
service and beside changes made elsewhere.

#### One turn of a series

A change (`CHANGE_ONE`) or removal (`DELETE_ONE`) of one turn names it by the
clock its start had (`original`), while the service gives every turn an id of
its own.  The id is looked for in this order:

1. The table's record of a changed or spread turn of the series with that name:
   `GET /me/events/{id}`, used when its `originalStart` gives the name.
2. `GET /me/events/{series}/instances` for 40 days either side of the original
   start (366 for a yearly or unknown rule), all pages.  The service lists a
   turn by where it is now, so the span is wide enough for a moved one.
3. The master with `cancelledOccurrences` and the `exceptionOccurrences`: a
   changed turn of the name is read by its id; the name's day among the
   cancelled ones (`OID.<id>.<date>`, the series' clock), or a master that is
   gone, says the turn is removed.

A turn is matched by the name its `originalStart` gives on the series' clock,
the same way the table names it, never by where it starts now.  Two turns of
one name, or more than twenty pages, are not a match.

| | Found | Removed, or no series | Not found |
| --- | --- | --- | --- |
| `CHANGE_ONE` | compared and `PATCH`ed as a whole event is | `conflict`; its record goes | `refused`, detail `TurnNotFound` |
| `DELETE_ONE` | `DELETE` | done; its record becomes that of a removed turn | `refused`, detail `TurnNotFound` |

The record of a turn removed here stays in the table as a removed turn, so the
series goes on naming it until the next round, which reads the master again.

A turn that cannot be found is never taken as removed: that would leave it at
the service while it is gone here.  A change with `tell` 0 is not sent when
anybody else is in that turn; guests of other turns do not count.  A turn moved
over the one before or after it is refused by the service
(`ErrorOccurrenceCrossingBoundary`, told as `crossing`).

| Where a change of a turn stops | What happens next |
| --- | --- |
| During the search | Searched again after a wait. |
| After the change or removal, before its answer is written | Found again: the new values there, or removed, done without sending. |
| Between the removals added after a creation | The creation is done again and adds the rest; none twice. |

Host tests: `tests/calendarsync-write-json-host-test.sh`,
`tests/calendarsync-write-host-test.sh`,
`tests/calendarsync-change-host-test.sh`,
`tests/calendarsync-turn-host-test.sh`.

## Copies

`core/copy.[ch]` makes a copy of one's own out of an account's event or series:
it has a new UID, `X-KEILAND-COPIED-FROM` names the event it came from, the
link is its `URL`, and no line names another person, so that putting it into an
account later sends nobody anything.

| Source | Copy |
| --- | --- |
| The service's own iCalendar is at hand | The differences written over it, its other lines kept; `METHOD`, `ATTENDEE`, `ORGANIZER`, `REQUEST-STATUS`, `CONFERENCE`, `X-GOOGLE-CONFERENCE` and `X-MICROSOFT-*` taken out. When it cannot be used, a file of its own (`MORE`). |
| A known zone, a date, no zone | As it is. |
| A zone nobody knows, with the moment | Written in UTC. |
| A series of an unknown zone, or spread or partly read with a rule that cannot be read | The turns held: the start, added dates and changed turns (`SPAN`). |
| A spread series whose rule and zone are read | The rule, the changed and removed turns. |
| Neither a moment nor a zone | Refused. |

What is left out is told: `SPAN`, `CUT` (notes), `PEOPLE`, `MORE`
(attachments and the like).  A copy is read back and compared before it is
given; `ce_copy_write` writes it beside the name, reads it back and renames it,
never over a file.  Host test: `tests/calendar-copy-host-test.sh`.

## Languages

Every text on the screen and in notifications comes from the `calendar`
catalogs (`userland/desktop/locale/{ja,de,es,fr,zh}/calendar.tr`), with the
texts not seen as literals listed in `userland/desktop/locale/calendar.keys`.
The window reads the catalog of the application's language at its start and
again when the language changes.  Dates are whole patterns (`{1}` places) so
that each language orders them; month, weekday and calendar names shown are
translated, while the logs, the files and the folder names stay English.  The
date fields stay `2027-01-05` and the times 24-hour.

`tests/calendar-view-host-test.sh` draws the months, the editor, the week and
the day in the five languages and checks that no text of the program is cut.
