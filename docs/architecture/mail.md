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
window.  The changes that wait and the marks of the table are in the same
directory's `waiting.[ch]`, for both programs too.

An account added by hand (IMAP and SMTP) is still served by a thread of Mail's
window itself, which keeps the messages in memory.

## The table of an account

| Key | Record |
| --- | --- |
| `i/<stream>/<id>` | one message; the value has the sync's 12-byte head, which `ol_item_get` takes off |
| `k/folder/<stream>` | one folder |
| `k/opened/<stream>` | `at`: seconds, when the folder was last at the front (written at most once an hour) |
| `k/service` | what the service can do |
| `k/moved/<key>` | `to`: the key the message of `<key>` has now |
| `k/body/<key>` | how far the message's body is: `state` (`asked`, `there`, `words` or `failed`), `error` (why it failed) and `opened` (seconds, when the user last asked for it) |
| `k/found` | the last search: `serial`, `text`, `done`, `more` (the service has more than is here) and `error` |
| `k/found/<serial>/<key>` | one result of that search, with the record of a message |

`<stream>` names a folder: the first sixteen hex digits of the SHA-256 of the
folder's id at the service.  `<id>` is the service's id of the message, with
`%XX` for `%`, `/` and control bytes.  A message whose key would be longer
than 480 bytes is passed over.

A body of a message is a file of the account's directory,
`body/<hh>/<h>.eml` (the message as it came) or `<h>.txt` (its words alone),
where `<h>` is the SHA-256 of the message's whole key and `<hh>` its first two
digits.

The sync's head of an item tells a live message from one the service deleted
while a change of it still waits.

A moved message has a new key, as its key names its folder.  A mark of a move
is followed only when the message is there under the new key, so that there is
no moment in which it is nowhere; at most eight marks are followed one after
another.  Writing a mark from one key to another removes the mark of the
opposite way, so marks never go round.

A body without a record, or with an unknown word, reads as not asked for.
The results of other searches are deleted when a new one is stored.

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

## Waiting changes

The window does not talk to a service.  A change the user makes is stored as a
file and sent by the resident; until then, and until the table has caught up,
the window shows the records of the table with the waiting changes laid over
them.  A change is a change of `libonline`'s queue: its `object` is the key of
the message (or `new-<uuid>` for a message to send) and its `patch` a small
JSON object.

| Operation | `patch` |
| --- | --- |
| read | `{"v":1,"read":0 or 1}` |
| move | `{"v":1,"from":stream,"to":stream}` |
| remove (for good, from the trash) | `{"v":1}` |
| send | `{"v":1,"mid","from","to":[address, ...],"subject","reply","draft"}` (`reply` and `draft` when there) |

The addresses and the `Message-ID` of a message to send are never cut or
changed: a message that would need it is refused, as is one whose patch would
pass the queue's limit.

Laying changes over a message goes through them in their order:

| Operation | Waiting or being sent | Refused by the service |
| --- | --- | --- |
| read | the flag replaces the message's | not laid over |
| move | the message is in the folder it goes to | not laid over |
| remove | the message is hidden | not laid over |
| send, unknown, or a patch that cannot be read | nothing | nothing |

A refused change is not laid over, so the message shows as the service has it:
a message hidden for good would be a lost one to its user.

A later change of the same message is joined into an earlier one that was not
sent:

| Earlier | Later | Result |
| --- | --- | --- |
| read | read | one read with the later flag |
| move from A to B | move from B to C | one move from A to C, also when C is A |
| anything else, or an earlier one that may have been sent | | not joined |

## A round

`mailsync` keeps each account in rounds.  A round takes what changed since
the last one, in this order, and takes each folder once:

| What | When |
| --- | --- |
| the list of folders | first after the start; 30 minutes after the last one; 5 minutes after it while the window is at the front; in the round after a folder turned out to be gone |
| the folders at the front | every round, first (when more than three folders are at the front, only the inbox is taken as such) |
| the inbox | every round |
| drafts, sent, archive, trash and junk | 30 minutes after their last round |
| a folder that was at the front within seven days | 30 minutes after its last round |
| every other folder | not taken; the list of folders tells its unread count |

| Case | What the round does |
| --- | --- |
| longer than 30 seconds | it stops after the page it is keeping, once it has kept one, and asks for another round at once, so that changes that wait get their turn; the next one goes on from that page |
| the process is stopped in the middle | the next start goes on from the last page kept |
| a folder is gone at the service | it is passed over, and the folders are listed again |
| one folder's answer cannot be read, or its mark has to wait | the others go on; the round ends with the first such error |
| the service cannot be reached or asks to wait, the sign-in is gone, there is no room, or the round is cancelled | the round ends there with that outcome, and the loop sets the state and the next time |
| an account of a service `mailsync` does not know | that account is broken; the others work |
| a change in `incoming/` | refused; it stays, blocked |

## Bodies and searches

Each account of `mailsync` has a second thread for what the window asks while
the user waits, so that a long first sync does not hold it up.  The window
asks on the control socket, and the answer comes in the table and in files.

| Op | Request | Answer |
| --- | --- | --- |
| 256 | `{"account":id,"key":"i/<stream>/<id>"}` | `{"error":0}` once queued; `EINVAL` for a key that is no message's, `EAGAIN` while the account has not begun |
| 257 | `{"account":id,"text":words}` | `{"error":0,"serial":n}`; the words are at most 200 bytes (else `EINVAL`), line breaks read as spaces |

A body (`k/body/<key>`):

| Case | What happens |
| --- | --- |
| it is there already | the service is not asked; `opened` moves to now, written at most once an hour |
| it is not there | `asked`, then the file, then `there` |
| the service has no such message | `failed`, word `gone` |
| no network, the service cannot be reached, asks to wait or fails, the sign-in is gone, the answer is cut off | it stays `asked`; tried again at the time the service gives (else after 60 seconds), when the network comes back, or after a good round |
| an answer that is broken or larger than 256 MiB | tried once more at once, then `failed`, word `damaged` |
| the disk is full | `failed`, word `disk` |
| refused | `failed`, the service's word, else `refused` |
| asked again after it failed | tried from the start |
| the key was moved | the message's new key is taken, and the state is recorded under it |
| asked while another body is fetched | that one finishes, then the newest ask |
| more than 64 asks waiting | the oldest is dropped, and its `asked` record with it |

The thread writes a body to `<file>.new`, renames it, and then records it, so
stopping at any point leaves no record of a file that is not there.  At its
start it removes the `.new` files, and an `asked` record whose file is there
becomes `there`; one without a file is fetched again when it was asked within
a day, and is removed otherwise.

A search (`k/found`):

| Case | What happens |
| --- | --- |
| asked | `done` 0 with the words, the results of the earlier search removed |
| answered | the results and `done` 1, `more` in one commit |
| failed | `done` 1 with the word; not tried again |
| no network | `done` 1 with the word `offline` at once, without asking the service |
| another search meanwhile | the earlier one's results are not kept |
| a body asked meanwhile | the body is fetched first, then the search is asked again |
| left unfinished by a stopped process | the next start ends it with `offline` |

**Reading ahead.**  On mains power, after a good round, and with nothing asked,
the thread fetches the bodies of the newest 200 messages of the inbox that
carry no file, newest first, one at a time.  Any answer but the body or "gone"
stops it until the next good round.  A compositor tells the power and the
network every 60 seconds.

**The cap.**  The files under `body/` take at most 1 GiB.  Past it, the bodies
opened longest ago go until 900 MiB remain, each record removed before its
files.
