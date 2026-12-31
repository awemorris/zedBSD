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

The compositor starts `mailsync` on a connection of its own
(`wayland/online-daemons.c`) and takes the news of new mail
(`kl_system_mail_arrived`, with a sign-in code found in it) from that
connection, so that a code reaches the browser while no window of Mail is open.
A window of Mail (`app_id` `mailer`) is still heard, for the accounts added by
hand; an `app_id` is only the program's own word.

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
| `k/send/<uuid>` | how far the send of the change `<uuid>` has come (see Sending) |
| `k/sent-draft/<uuid>` | for a draft written in Mail: `change`, the change that sent it, and `at` |
| `k/drafts` | `mark`: what the drafts looked like when they were last counted before a removal (see Removing an account) |
| `k/tidied` | `at`: seconds, when what is no longer needed was last taken away (see What is taken away) |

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

## What the window changes

The window stores a change of a message of an account the resident keeps as a
file in the account's `incoming/` (`ol_incoming_put`, written to the disk),
and asks the resident to take it.  A table that says `MB_CAN_MOVE` offers the
changes below; without it the window changes nothing of the account.

| What the user does | Change | Also needs |
| --- | --- | --- |
| opens an unread message | read | |
| Archive | move to the folder with the archive role | such a folder, and the message not in it, in the sent messages or in the drafts |
| Delete, outside the trash | move to the trash | a trash folder |
| Delete, in the trash, after a question | remove | `MB_CAN_REMOVE` |

The window shows the change at once; the next form of the account, read from
the table with the waiting changes laid over it, confirms it.  A change that
cannot be stored is told, and the account is read and shown again as it is.
The changes the service refused are counted on the status line; pressing it
asks the resident to discard them (a refused message to send is left).

### Writing

The window keeps a message being written for such an account as a draft (see
Drafts).  It hands what is written to the thread that reads the accounts
2 seconds after the first change not yet saved, and at once before something
else takes the place of the compose or the window closes; a message emptied
entirely is removed.  A save that fails keeps the writing and is tried again,
and holds closing the window once.  A kept draft opened again is composed from
it, with the files it names.  When the account is gone, what is written is
saved in the local `Drafts` folder (see Mail on this computer).

The window sends for the Microsoft and Google accounts whose table says what
they can do (the resident has read them).  The thread that reads the accounts
does it in this order, so that the message is at every point in Drafts or on
its way:

1. the draft is stored with every file (an account being removed: the message
   goes to the local `Drafts` folder instead and is not sent);
2. the message and its change, which names the draft, are put into
   `incoming/`;
3. the draft is taken away, and the resident is asked to take the change.

The window makes the change's uuid once for the writing, so that pressing
Send again after a failure that may have stored the change does not send it
twice.  While the thread has the message, Send does nothing and the writing is
not kept; closing it then is safe, as the draft is stored first.

When it cannot be told whether the change was stored, the next Send looks for
it first.  A message changed since is not put while the earlier version waits
in the Outbox.  When the earlier version was already sent, the user is told so
once, and the Send after that sends the changed message as one of its own.

This holds also when the window is closed and the draft opened again.  Before
a message is put, its draft notes the send: the change's uuid (`send_uuid`),
a mark of what was written (`send_mark`, 16 hexadecimal digits) and the name
of the draft that change names (`send_draft`).  A draft opened with the note
is looked for first in the same way, and the note leaves the draft once no
earlier version can be there.

## A round

`mailsync` keeps each account in rounds.  A round takes what changed since
the last one, in this order, and takes each folder once:

| What | When |
| --- | --- |
| the list of folders | first after the start; 30 minutes after the last one; 5 minutes after it while the window is at the front; in the round after a folder turned out to be gone; after a read, a move or a removal, 60 seconds after the last one or later |
| the folders at the front | every round, first (when more than three folders are at the front, only the inbox is taken as such) |
| the inbox | every round |
| drafts, sent, archive, trash and junk | 30 minutes after their last round (Sent also in the round after a message was sent) |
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
| a change in `incoming/` | sent by the queue (below); a service without the request refuses it, and it stays, blocked |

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

## Sending changes

The resident sends the changes of an account through `libonline`'s queue,
one message's changes in their order (`mailsync/change.[ch]`).  A service only
makes one request at a time (`struct mail_remote`): it marks read, moves,
removes for good, and tells which folder a message is in.  A service without
these requests refuses every change, which is kept.

| Case | Read | Move | Remove (for good, from the trash) |
| --- | --- | --- | --- |
| done | the flag goes onto the item where it is now | the body and the mark `k/moved` are moved over, and the item of the new folder comes with the end of the change | the item goes |
| the service has no such message | done (the item goes) | done (the item goes) | done |
| moved to another folder elsewhere | sent by its id; the flag goes onto the table's item | moved where asked (the later wins) | **not removed unless it is in the trash**; the change is dropped and the item is written where the message is |
| the answer was cut | sent again | asked where it is: there, done; still where it was, moved again; in another folder or nowhere, done | sent again (gone: done) |
| a conflict (409, 412) | sent again | sent again | sent again |
| refused | kept with the word (the window shows the message as it was) | likewise | likewise |

| Case | What happens |
| --- | --- |
| a change made before an earlier move (its `object` is the old key) | `k/moved` is followed to the message's key now |
| a message was sent | the Sent folder is read again in the next round |
| a read, move or removal was made | the list of folders (their unread counts) is read again, but not sooner than 60 seconds after the last time |
| an account was removed and added again (changes kept with the word `returned`) | reads, moves and removals are dropped; sends are left for the user, except one already accepted, which only goes on to its copy |

A moved message gets its body under the new key before the old one goes: the
files are linked to the new names, the mark and the body's state are committed
together, and only then are the old names removed.  Stopping anywhere loses
neither the message nor its body.

### Microsoft Graph

Every request, reads and writes alike, asks for the ids that stay when a
message changes folder (`Prefer: IdType="ImmutableId"`), so a move keeps the
id and a move whose answer is cut is found again by it.  Such an id still
changes when a message goes to an online archive mailbox or is exported and
imported again; it then reads as gone.

| Change | Request (`mailsync/graph-write.c`) |
| --- | --- |
| read, unread | `PATCH /me/messages/{id}` with `isRead` |
| move | `POST /me/messages/{id}/move` with the folder's id |
| remove | `POST /me/messages/{id}/permanentDelete`; an account without it takes `DELETE /me/messages/{id}` |
| where it is | `GET /me/messages/{id}?$select=id,parentFolderId` |

Graph documents no condition (`If-Match` or the like) on either way of
deleting.  So one gap stays: a message another client takes out of the trash
after the resident asked where it is, and before the request to remove it
arrives, is removed all the same.

### Gmail

A label is a folder, so a message with two labels is in both; the messages in
none of the service's own places are in the archive (`mailsync/gmail*.c`).

| What | How |
| --- | --- |
| a folder's first reading | the mailbox's history number, then the newest 25 whatever their age, then the last 90 days (at most 10,000) |
| the changes after it | the history of the whole mailbox from that number; each message it names is looked at as it is now: in the folder, or gone from it |
| history too old | read again from the start, the old records shown meanwhile |
| one message | asked by itself (`format=metadata`); the last 1,000 taken are kept in memory, so a message in several folders is asked once |
| a body | `format=raw`, base64url inside JSON, received into an unnamed file and decoded a piece at a time |
| a search | the words as written (the service reads `from:` and the like), 25 results, each told in one folder |

The service counts a weight per request, with a limit per person per minute.
`mailsync` spends at most 3,000 a minute for Google, half of the limit, as
another machine of the same person may be reading too.

The changes are changes of labels (`mailsync/gmail-write.c`), so a message
keeps its id when it moves.  Nothing is removed for good.

| Change | Request |
| --- | --- |
| read, unread | `POST .../messages/{id}/modify`, the label `UNREAD` off or on |
| move | one `modify`: the label of the folder gone to on (the archive has none), that of the folder left off (into the trash a label of the user's stays, as in Gmail itself, so the message comes back to it); into the archive, the junk or the trash also off the inbox |
| a sent message or a draft | only into the trash; a move into Sent or Drafts is refused, with no request |
| where it is | `GET .../messages/{id}?format=minimal`: the folder the table has it in while it is there, else trash, junk, inbox, drafts, sent, a label of the user's, the archive |

`modify` is used rather than `trash` and `untrash`, as one request cannot
leave a message in no folder between two.

## Sending

A request to send cannot be made again without the chance of a second copy,
and a request whose answer is cut may or may not have been taken: a draft that
is still at the service is no proof that it was not (it may only be waiting
there).  The rules are one for all services (`mailsync/send.[ch]`); a service
only says how its own requests are made.

The record `k/send/<uuid>` holds `stage`, `draft` (the service's id of the
draft), `attached` (the files it has), `since` (when the last request was
about to be made), `maybe`, `told` (the user was told it could not be sent)
and `copies` (failed tries of the copy); what is 0 or absent is not written.

| Stage | Means |
| --- | --- |
| none | nothing was done yet |
| `draft` | the service has a draft of the message |
| `send` | the last request, which delivers, was made or is about to be |
| `sent` | it was accepted; only the copy into the Sent folder is left |

1. Right before the last request the stage `send` is committed.  When that
   commit fails, the request is not made.
2. What stopped at `send`, or carries `maybe`, may have arrived.  `maybe` is
   never cleared once set.  Nothing is sent again by itself: a proof that it
   arrived settles it; without one, the change is kept with the word
   `unknown` and the user is asked.
3. Only 401 and 429 surely turned the request away before it was looked at,
   and only the codes a service names are surely a refusal.  Every other
   answer, 404 too, is not known.
4. A record that cannot be read, and a change taken from a damaged table, are
   not known either.
5. After `sent` nothing says the message was not sent: the copy into Sent is
   tried three times, then it is done without it.
6. "Try again" asks the service first.  Only the choice made knowing that it
   may arrive twice sends again.
7. A draft at the service is taken away only while `maybe` is not set.

The queue removes `k/send/<uuid>` in the same commit that finishes the change
or discards it; the sending code never removes it.  A trouble of a sending
server of its own (SMTP), or a wait the last request got, holds back only the
sends, not the account's other changes.

### Sending with Microsoft Graph

Graph sends in two requests (`mailsync/graph-send.c`): the first makes a
draft of the whole message and delivers nothing, the second sends the draft.
`sendMail` is not used: a cut answer to it would leave nothing that tells
whether it was taken.

| Step | Requests |
| --- | --- |
| prepare | the draft of the record, if it is still there (`GET ?$select=id,isDraft`; no draft any more: it had been sent); else one of the same `Message-ID` in Drafts; else `POST /me/messages` with the message as base64 `text/plain` |
| send | `POST /me/messages/{id}/send` |
| proof of arrival | the draft has become a sent message, or the `Message-ID` is found in Sent |
| remove the draft | `DELETE`, only after the service answers that it still is one |

The codes that surely refuse are `ErrorInvalidRecipients`,
`ErrorSendAsDenied`, `ErrorAccessDenied` and `ErrorMessageSizeExceeded`.  A
service keeps the copy in Sent itself.

A message larger than 2,900,000 bytes does not fit one request
(`mailsync/graph-attach.c`).  Its draft is made of the message without its
attachments, which are then added one by one, and the record counts them
(`attached`).  One under 3,000,000 bytes goes in one `POST .../attachments`;
a larger one goes in pieces of 3,932,160 bytes to the address
`createUploadSession` gives, which must be an Outlook host and is kept
nowhere.  It is refused with the word `large`, before any request, when it has
no attachment, when its attachments are more than 25 MiB together, or when the
rest does not fit one request.

A cut answer may have added its attachment.  So for a draft that was there
before, and before an upload that failed is started over (twice in one try),
the service is asked what the draft has: the counted ones, or those and the
next one, go on from there; anything else has the draft removed (only while
`maybe` is not set) and made again, once.

### Sending with Gmail

Gmail sends in two requests too (`mailsync/gmail-send.c`): the first uploads
the whole message, attachments and all, as a draft, the second sends the
draft.  `messages.send` is not used, for the same reason as `sendMail`.  Gmail
takes the draft away when it sends it and puts a new message into the sent, so
a draft that is gone proves nothing: the user can delete one.

| Step | Requests |
| --- | --- |
| prepare | the draft of the record, if it is still there (`GET drafts/{id}`; gone: the sent is looked through, as for the proof); else one of the same `Message-ID` among the drafts; else, when a draft had been uploaded before (the stage `draft` without an id), the sent, as the user may have sent it elsewhere; else the conversation of the mail answered (`In-Reply-To`), and `POST /upload/.../drafts?uploadType=multipart` |
| send | `POST .../drafts/send` |
| proof of arrival | the `Message-ID` is found in the sent; else a message of the draft's conversation in the sent has it, as `Message-ID` or as `X-Google-Original-Message-ID` |
| remove the draft | `DELETE drafts/{id}`, only after the service answers that it still holds it |

The record's `draft` holds the draft's id and its conversation's id.  A
message of more than 36,700,160 bytes is refused with the word `large`, before
any request.  Surely refused are a receiver Google cannot take
(`invalidArgument` whose message names the header), with the word `address`,
and too large (413), with `large`; a 403 that tells of a limit turned the
request away unread, as 401 and 429 do.  Everything else is not known.  The
service keeps the copy in the sent itself.

## What is told

While an account is in use, `mailsync` tells the user through the compositor
(`mailsync/arrive.[ch]`) what a closed window of Mail cannot: new mail of the
inbox, a sign-in code, and a message that could not be sent.  Accounts added
by hand are told by Mail's window.  The notifications are sent as `mailer`, so
that the user's setting for Mail's notifications covers them, and pressing one
starts Mail.

New mail is told of the folder that plays the inbox, only:

- A message is new when a page of the changes since a mark brings it and the
  table did not have it before the page was committed.  It must be unread, not
  a draft, and dated within the last hour (ten minutes ahead of the clock at
  most).  A first reading, a reading from the start after a mark that was too
  old, and search results tell nothing.
- It is told after the page is committed, so that a window has the message.
  One that the waiting changes take out of the inbox or mark read is left out.
- Up to three messages of a round are told one by one (`New mail from` and the
  sender's name, or its address; the words are the subject, or
  `(No subject)`).  More are told in one line with their number and the
  account's address.  Up to 64 messages of a round are kept; the rest are
  only counted.
- A message told one by one is also told to the compositor as an arrival
  (`kl_system_mail_arrived`: the account's address, the sender, the subject).
  When it is dated within ten minutes and is at most 1 MiB, its body is
  fetched into a file under `body/` whose name goes at once, and the sign-in
  code found in it is told with it; otherwise the code is empty.

A send that is blocked is told once: `A message could not be sent` and its
subject, or in one line when there are four or more.  The mark `told` of its
record is committed before it is told, so that a stop between the two loses
the notification rather than repeating it.  A record that cannot be read is
left as it is and not told (Mail's Outbox shows the send); a send held with
`returned`, and one at the stage `sent`, are not told.

No subject, sender, address or code is logged, and no code is kept outside the
body it came in.

## Mail on this computer

Mail that belongs to no account any more is kept below `~/Documents/Mail`
(`mailsync/local.[ch]`): a folder is a directory, a message is one file of the
whole message (raw MIME, attachments included), and the user may add, rename
and delete both with other programs.  The name of a message's file is
`<YYYYMMDD-HHMMSS>-<16 hex digits>[-u][-d].eml`, its date in UTC, `-u` an
unread message and `-d` a draft, so that no index is needed and a mark never
rewrites a message.  Another `.eml` file is a read message like any other.

| Case | What happens |
| --- | --- |
| the root | made when missing, mode 0700; its `Trash` only then |
| a folder's path | below the root, `a/b`; no empty, hidden, `.` or `..` segment, no control character, at most 8 deep |
| a symbolic link below the root | never followed, and not listed |
| a message put | written under `.tmp-<16 hex>`, flushed, read back by another descriptor and compared, renamed without replacing, the directory flushed |
| a message moved where its name is taken | new hex digits, 8 times, then `EEXIST` |
| a message deleted | to `Trash`; in `Trash`, for good |
| a folder removed | only when it holds nothing but temporary files; the root and `Trash` stay |
| temporary files older than a day | removed by the next put into that folder |

A message is at most 256 MiB, and at most 1,000 folders are listed.

## Drafts

A message being written for an account is kept in `drafts/` of the account's
directory (`mailsync/draft.[ch]`, both programs), and goes away with the
account's copy.

| File | What |
| --- | --- |
| `<uuid>.json` | `{"v":1,"to","cc","subject","body","reply_id","reply_key","files":[{"n","name","type","size"}],"saved","unsure":1,"from_change","send_uuid","send_mark","send_draft"}`; what is empty or 0 is left out. The last three note a send that may be there already (see Writing); they are read only together and of their shape, else taken as none and the draft is read all the same |
| `<uuid>.<n>` | the bytes of one attachment; `n` from 1, never used twice in a draft |

| Case | What happens |
| --- | --- |
| a save | every named attachment must be there; the text goes to `.tmp-...`, flushed, renamed over, the directory flushed; then the attachments no longer named are removed |
| an attachment added | its bytes are put first, the same way; no draft names them until the next save |
| a removal | the text, the directory flushed, then the attachments |
| a read | a named attachment missing or of another size makes the draft damaged (`EIO`); a newer version's is `ENOTSUP` |
| limits | 1 MiB of text, 1,000 drafts (`EDQUOT` for a new one), 16 attachments and 25 MiB |
| sweeping | temporary files and attachments no draft names, older than a day; a damaged draft keeps its files |

What a draft is, next to the changes that wait (`mb_draft_state`, the first
row that holds):

| Case | State |
| --- | --- |
| a waiting send names it (`patch.draft`) | going: the send has it |
| `k/sent-draft/<uuid>` is there and its change was not discarded | going |
| taken back from a send (`from_change`) that still waits | moving: still the send's |
| ... that was done | going |
| ... that was discarded | the user's |
| ... of which there is no record | the user's, but it may have been sent |
| anything else | the user's |

What all drafts look like (`mb_drafts_mark`) is the SHA-256 over
`<name>\n<size>\n<SHA-256>\n` of each file of `drafts/` not beginning with `.`,
in the order of their names.

As a message (`ml_compose_draft`), a draft has no `From` and no `Message-ID`,
its receivers as written, and `X-Keiland-Unsure: 1` when it may have been sent.

## What is taken away

So that months of mail do not keep growing the table and `body/`, `mailsync`
takes away what the account no longer needs (`mailsync/tidy.c`), once a day:
at the end of a round that succeeded and has nothing left to fetch, when the
last pass is at least 24 hours old (or written in the future, after a clock
set back).  Nothing is asked of the service, so what goes can be had from it
again, by a search or by a later change of it.

| What | When it goes |
| --- | --- |
| `i/<stream>/<id>` | dated more than 180 days ago, not among the 50 newest of its folder, and no waiting change |
| the same, by number | while the account holds more than 50,000 after that: the oldest first, keeping the 50 newest of each folder and those a change waits for |
| a record without a date | kept by the 180 days; counted as the oldest by the number |
| `k/body/<key>` and its files | no message under that key in the table, not a result of the last search, and `opened` more than 7 days ago (never while `asked` or `words`) |
| a file of `body/` no record names, and a `.new` | written more than a day ago |
| `k/moved/<key>` | no message under the old key and no change names it: at once when it leads to no message, otherwise at the next pass after it was first found so (noted with `seen`), so that a window looking at the old key can read again |
| `k/sent-draft/<uuid>` | more than 30 days old, no draft of that name left and no change of it waiting |
| `k/send/<uuid>` | its change no longer waits and its record says `done` or `discarded` |
| `k/opened/<stream>` | more than 30 days old, or the folder is gone |

What a waiting change, a message to send or a draft points at is kept however
old: the message it changes under every name it has had, the one it answers,
the draft it was written in.  Mail's window writes changes into `incoming/`
and stores drafts while the pass runs, so this is gathered again right before
each commit.  When a change or a draft cannot be read it may point at
anything, and no message, body, mark or send record goes that day.  Messages
deleted at the service that still wait for a change are left to the queue.
When the newest message is half a year or more before now, the clock may be
wrong, and nothing goes that day.

The thread of bodies is held off while a body's record and file are removed,
so that a body it has just asked for stays.  Records go in commits of at
most 500, before the files they name, so that stopping at any point leaves a
table that is right; the rest goes the next time.  A pass that fails is
logged and left to the next day, and does not change the round.

## Removing an account

When an account is removed, or its use for mail is turned off, the resident is
held and asked what is not at the service yet (`mailsync/keep.[ch]`, the
kind's `unsent`, `keep` and `forget`).

| Thing | Word | Kept |
| --- | --- | --- |
| a message waiting to be sent, in any state, but one the service accepted (stage `sent`) | `sending` | yes |
| a draft that is the user's (see Drafts), a damaged one, and attachments left without a draft | `draft` | yes |
| a waiting mark as read, move or removal (not a blocked one) | `flag`, `moved`, `removed` | no |
| a change the loop counts as damaged (`unreadable`, `damaged`) | the loop's `damaged` | no |

Keeping writes them into `~/Documents/Mail/Unsent <address> <date>` (the
address with `/` and control characters as `_`, at most 200 bytes), each as a
draft of this computer (see Mail on this computer):

| Thing | File |
| --- | --- |
| a message to send | its message without `Message-ID`, dated when it was queued |
| a draft | `ml_compose_draft`, dated when it was saved |
| either, when it may have been sent | `X-Keiland-Unsure: 1` first |
| a damaged draft | its `.json` as `<date>-<16 hex>.txt`, and every attachment left |
| an attachment of a damaged draft, or one left without a draft (a save stopped before the draft was written) | `<date>-<16 hex>-<name>` when the draft names it, `<date>-<16 hex>.bin` otherwise |

All are kept or none: a message file that is missing or of another size, a
full disk or a draft changed meanwhile (`EAGAIN`) leaves no folder, and the
account stays.  With nothing to keep there is no folder.

Counting records in `k/drafts` what the drafts look like (`mb_drafts_mark`),
taken before they are read.  Keeping checks the bytes it writes against it,
then looks at the drafts once more when all is written,
and `forget`, called when the removal is marked and again right before the
account's copy goes, answers `EAGAIN` when the drafts differ or were never
counted.  Nothing here changes or removes anything of the account.
