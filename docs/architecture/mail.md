# Mail

Status: design

This document describes how Mail keeps the mail of an account: who talks to
the service, what the window reads, and the records between them.

## Scope

A resident program, `mailsync`, talks to the mail services.  It keeps what it
learns in one table per account (`libonline/db.h`), and Mail's window only
reads that table.  The window therefore needs to know nothing about a service,
and the same window serves every kind of account.  The records and their keys
are made and read by one part that both programs compile,
`userland/desktop/mailsync/mailbox.[ch]`; it uses neither the network nor a
window.

An account added by hand (IMAP and SMTP) is still served by a thread of Mail's
window itself, which keeps the messages in memory.

## The table of an account

| Key | Record |
| --- | --- |
| `i/<stream>/<id>` | one message; the value has the sync's 12-byte head, which `ol_item_get` takes off |
| `k/folder/<stream>` | one folder |
| `k/service` | what the service can do |

`<stream>` names a folder: the first sixteen hex digits of the SHA-256 of the
folder's id at the service.  `<id>` is the service's id of the message, with
`%XX` for `%`, `/` and control bytes.  A message whose key would be longer
than 480 bytes is passed over.

A body of a message is a file of the account's directory,
`body/<hh>/<h>.eml` (the message as it came) or `<h>.txt` (its words alone),
where `<h>` is the SHA-256 of the message's whole key and `<hh>` its first two
digits.

### Rules of the records

Every record is a JSON object with `"v": 1`.  A reader passes over fields it
does not know, and refuses a record of a newer version.

The writer makes texts fit: they are valid UTF-8 (a byte that is not part of
a character becomes U+FFFD), and control characters become spaces.  Texts
that are shown are cut at a character; texts that name something (an address,
an id, a label) are left out when too long, because a cut one names something
else.  A reader refuses a record over a limit.  Empty texts are not written.

### A message

The fields are written in this order.

| Field | Holds | Limit | When absent |
| --- | --- | --- | --- |
| `from` | `[name, address]` | 255 and 320 bytes | no sender |
| `to`, `cc` | arrays of `[name, address]` | 50 people together | no one |
| `more` | receivers that were left out | 0 or more | 0 |
| `subject` | the subject | cut at 1,000 bytes | none |
| `date` | seconds; 0: not known (always written) | | 0 |
| `mid` | `Message-ID` | left out past 998 bytes | none |
| `preview` | the start of the body's words | cut at 1,020 bytes | none |
| `read`, `draft`, `file` | 0 or 1; `file`: it carries a file (always written) | | 0 |
| `size` | bytes; -1: not known (always written) | -1 or more | -1 |
| `labels` | the folders it is in, where one message is in several | the first 100, each 255 bytes | none |
| `thread` | the service's name of the conversation | left out past 128 bytes | none |

A receiver without an address, or with one too long, is not written and is
counted in `more`, as are receivers past the fiftieth (`to` comes first).  A
sender with only a name is written with an empty address; a sender whose
address is too long is not written at all.

### A folder

| Field | Holds |
| --- | --- |
| `id` | the service's id, 1 to 1,024 bytes (required) |
| `name` | the name, cut at 255 bytes |
| `parent` | the stream of the folder it is in; absent: none |
| `role` | `inbox`, `sent`, `drafts`, `archive`, `trash` or `junk`; absent or unknown: none |
| `unread` | the number of unread messages; absent: not told |

A table holds at most 2,000 folders.  Folders with a role are listed first, in
the order above, then the others by name.  When the service no longer tells a
folder, its record is removed; its messages are forgotten first.

### What the service can do

| Field | Holds |
| --- | --- |
| `remove` | 1: a message can be deleted for good from the trash |
| `move` | 1: a message can be moved |
| `search` | 1: the service can search |

A table without this record tells nothing, and everything reads as 0.
