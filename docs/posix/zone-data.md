Time zone data: the ZEDZONE 1 text
==================================

Status: specification of the source text of the C library's time zone table

The time zones the C library knows by name (`TZ=Asia/Tokyo`, the name in
`/etc/timezone`) are written in a text of zedBSD's own, kept in
`src/libc/timezone/zones/`.  The tool `src/libc/timezone/gen-zones.py` reads
only those files and writes `src/libc/timezone-data.c`, which libc links
statically; libc opens no file to find a zone.  The output is committed, and
running the tool again must give the same bytes
(`tests/timezone-gen-host-test.sh` checks it).

## Files

One file for each first part of a name (`Asia`, `Europe`, `America`,
`Australia`, `Pacific`, `Africa`, `Etc`).  A zone and its aliases are kept in
the same file.  A name is the one programs ask for (the names are the
interface that `TZ`, ICU, Java and Python share); what a zone says is written
here.

## Lines

A file begins with the line `ZEDZONE 1`.  Then, one to a line:

| Line | Meaning |
| --- | --- |
| `version 2026.12` | The version of the data.  Every file states the same one. |
| `zone NAME` | Begins a zone.  At the first column. |
| `<tab>rule TIME TZSTRING` | From TIME until the next line, the zone follows the POSIX TZ string. |
| `<tab>fixed TIME OFFSET ABBR [dst]` | From TIME until the next line, the zone holds one kind of local time: OFFSET east of UTC as `+HH:MM` or `-HH:MM`, named ABBR, and `dst` if it is daylight saving time. |
| `alias NAME ZONE` | A second name for a zone.  At the first column. |
| `# ...` | A comment; also at the end of a line.  A short note of ours. |

TIME is an instant in UTC, `YYYY-MM-DDTHH:MMZ`.  Every time is a UTC instant:
there is no wall clock time and no rule shared between zones.  ABBR is three
to six letters, or `<+08>` (three to six of letters, digits, `+` and `-`)
between brackets; the brackets are not part of the name.  TZSTRING is a POSIX
TZ string (see `tzset(3)`): a daylight saving part is always followed by its
two rules, and a time of a rule is from 0 to 24 hours.

An irregular year is written as two `fixed` lines, one for each change.  A
year that follows a regular rule needs no line of its own: a `rule` line
covers all the years until the next line.

## Checks of the tool

The tool refuses the text unless:

- the first line of a file is `ZEDZONE 1` and all files state one version;
- each zone has a first line at `1970-01-01T00:00Z` and a last line that is a
  `rule`, and the lines are in strict time order;
- every offset is within 25 hours of UTC, every abbreviation has the form
  above, every time exists and is before the year 2106;
- every name is valid as in `/etc/timezone` (1 to 64 letters, digits, `/`,
  `_`, `+`, `-`, not beginning with `/` or `-`, without `..` or `//`), and no
  name is defined twice;
- every alias names a zone, not another alias;
- the last rule carries on from the last change before it.

## What the C library does with it

The tool lays each zone out as the kinds of local time it has had, the instants
at which it changed from one to the next, and the last rule.  Until the year
after the beginning of the last `rule` line the changes are listed one by one
(a `rule` line is expanded into the instants of its changes); from then on
the rule alone decides, and so does every instant after 2037.  Before
`1970-01-01T00:00Z` the first kind holds; the system keeps no earlier
history and leap seconds are not counted.

`localtime_r`, `mktime` and `strftime` (`%z`, `%Z`) use the kind in force at
the instant, so that a time in 1990 is shown in the offset and the name of
1990.  The name a broken-down time gives (`tm_zone`) is a constant string
of the table.  `TZ` set to a POSIX string of the user's is read as before.

## Adding or changing a zone

Write the zone in its file, run `python3 src/libc/timezone/gen-zones.py`, run
`python3 userland/desktop/libbrowser/tools/gen-intl-zones.py` (the browser's
`Intl` reads the same zones through its own committed table), and
run `tests/timezone-gen-host-test.sh` and `tests/timezone-system-host-test.sh`.
The second compares every name of the table with the host's C library from
1970 to 2100, so a wrong instant is found.
