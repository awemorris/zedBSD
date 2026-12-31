# SMB client

Status: the wire, names, statuses, keys, signatures, the session with its
trees, ECHO, LOGOFF, the requests on a handle (open, close, read, write,
flush, change, transact), the requests that name a path, listings, giving a
request up and the list of a server's shares are in the tree

## Purpose

A client of SMB 2.1, 3.0, 3.0.2 and 3.1.1, written from Microsoft's public
specifications (MS-SMB2, MS-NLMP, MS-SPNG, MS-ERREF, MS-FSCC) and the NIST
ones.  There is no SMB1.  Its user is Remote Files ([remote-files.md](remote-files.md)).

## The shape

The client is a state machine that does no I/O, starts no thread and keeps no
clock: its caller owns the socket and the time, sends what the client wants
sent and gives it what arrived.  `userland/base/libsmbclient` is a list of
sources (`sources.mk`) and not a library: a program builds them into itself,
together with the list of `userland/base/libntlm`, and links libcrypto.  There
is one user, no ABI is promised, and no name is taken that a package of another
SMB implementation would also install.

| Part | Files | What it does |
| --- | --- | --- |
| Interface | `smb-client.h` | the connection, its requests and its replies |
| Connection | `smb-client.c`, `smb-client-private.h` | frames, credits, message ids, the requests on their way |
| Session | `smb-session.c` | NEGOTIATE, the sign-in, trees, the check of the negotiation, ECHO, LOGOFF |
| Files | `smb-file.c` | the requests on a handle and their answers, the handles the engine closes itself |
| Paths | `smb-path.c` | the requests that name a path, listings and their entries |
| Wire | `smb-wire.[ch]` | little endian integers, the header of a message, the checks of places told by the server |
| Names | `smb-name.[ch]` | paths and names between UTF-8 and UTF-16LE, and FILETIME |
| Statuses | `smb-status.c` | NTSTATUS to errno and to a name |
| Shares | `smb-rpc.[ch]` | the list of a server's shares on its pipe `srvsvc`, apart from the engine |
| Cryptography | `smb-crypto.[ch]` | the negotiation hash, the key derivation, signatures, encrypted frames |
| Sign-in | `userland/base/libntlm` | NTLMv2 and SPNEGO |

## What is not here

| Not here | Why |
| --- | --- |
| SMB1, dialect 2.0.2 | 2.0.2 serves only Windows Vista and Server 2008, with 64 KiB requests at most |
| Kerberos | only Active Directory needs it, with a KDC, keytabs and clock agreement; SPNEGO keeps room for it |
| DFS | referrals are a protocol of their own and need connections to other servers; `STATUS_PATH_NOT_COVERED` is `EOPNOTSUPP` |
| multichannel | it gains speed with several network cards, not with one |
| compression | little gain on a LAN, and decompression after decryption widens the attack surface |
| RDMA, QUIC, named pipes in general | not in the target machines, or TLS over UDP; a pipe is used only to list shares |

## Reading what a server sends

A position and a length that the server told are always checked by one
function, `smb_wire_slice`: inside the message, not before the place the
structure starts at, in 64 bits without adding the two.  Anything else that
does not fit the shape of an answer is refused.

A frame that is broken (its chaining, its signature, a message id nobody
asked for, a wrong type) ends the connection.  An answer whose frame is right
and whose content is not fails only its request.

## Names and times

A path is parted at `/` and joined with `\`; an empty part, `.`, `..` and a
slash at either end are refused.  Names are UTF-8 on this side and UTF-16LE on
the wire; a lone surrogate written in three bytes goes there and back, other
broken UTF-8 is refused.  What a Windows server cannot hold in a name goes to
the private use characters that Services for Macintosh defined (Microsoft KB
Q117258), which macOS uses too:

| Character | On the wire | Character | On the wire |
| --- | --- | --- | --- |
| 0x01 to 0x1F | U+F001 to U+F01F | `>` | U+F024 |
| `"` | U+F020 | `?` | U+F025 |
| `*` | U+F021 | `\` | U+F026 |
| `:` | U+F022 | `\|` | U+F027 |
| `<` | U+F023 | a last space or `.` | U+F028, U+F029 |

A local name that already has one of these characters where they would be read
back is refused, so that no two names become one.  A name is not folded or
normalized.  A FILETIME (100 ns since 1601) of 0 or beyond 2^63 reads as 0.

## Keys, signatures and encryption

With dialect 3.1.1 a SHA-512 hash is taken over the negotiation and every
request of the sign-in and the answers that ask for more, not the last answer.
The keys come from the session key of the sign-in by the SP 800-108 counter
mode with HMAC-SHA256:

| Key | 3.0 and 3.0.2 (label, context) | 3.1.1 (label; the context is the hash) |
| --- | --- | --- |
| signing | `SMB2AESCMAC`, `SmbSign` | `SMBSigningKey` |
| client to server | `SMB2AESCCM`, `ServerIn ` (with a space) | `SMBC2SCipherKey` |
| server to client | `SMB2AESCCM`, `ServerOut` | `SMBS2CCipherKey` |

The length of the derivation (the "L" of MS-SMB2 3.1.4.2) is 256 bits for the
cipher keys of the two ciphers of 256 bits and 128 otherwise; the signing key
is always derived with 128.  MS-SMB2 gives 256 for those ciphers without saying
how it applies to the signing key; a running server confirms 128.  The session
key of NTLM is 16 bytes, so it is also the full session key that 3.1.1 takes
for the ciphers of 256 bits (MS-SMB2 3.2.5.3.1); a sign-in with a longer key
would have to pass all of it.  With 2.1 the session key signs and there is no
encryption.  A signature is HMAC-SHA256, AES-CMAC or AES-GMAC of the whole
message with the signature field zero.  Every request of a session with keys is
signed unless it is encrypted, and every answer of such a session must be
signed, except interim ones, unsolicited ones and those that were decrypted; a
wrong or missing signature ends the connection.

An encrypted frame is the 52-byte transform header and then the messages under
AES-CCM or AES-GCM, with 128 or 256 bits of key.  The nonce is a 64-bit count
of the sending key: the key and the count live in one structure, the count only
grows, and when it is used up nothing is sent.  A frame whose tag does not
check gives not one byte.

## The connection

```
client                                   server
  NEGOTIATE                        ->
                                   <-    dialect, sizes, cipher, way to sign
  SESSION_SETUP (NTLM NEGOTIATE)   ->
                                   <-    MORE_PROCESSING_REQUIRED (NTLM CHALLENGE)
  SESSION_SETUP (NTLM AUTHENTICATE)->
                                   <-    SUCCESS, the session's flags: READY
  TREE_CONNECT (\\host\share)       ->
                                   <-    the tree, its kind and flags
  IOCTL VALIDATE (3.0, 3.0.2, 2.1) ->
                                   <-    the NEGOTIATE repeated; then the tree is reported
  ECHO, requests in the tree       ->
  TREE_DISCONNECT, LOGOFF          ->
                                   <-    after LOGOFF the connection has ended
```

Every dialect of the range asked for is offered in one NEGOTIATE; 3.1.1 adds
the contexts for the hash (SHA-512), the ciphers (AES-128-GCM, AES-256-GCM,
AES-128-CCM, AES-256-CCM, preferred in this order), the ways to sign (GMAC,
CMAC, HMAC-SHA256) and the server's name.  The password is turned into its NT
hash when the connection is made; the hash, the random bytes of the sign-in
and the session key are wiped as soon as the sign-in no longer needs them,
and everything secret is wiped when the connection ends for any reason.  All
random bytes are drawn when the connection is made, so that nothing later
fails for want of them.

An anonymous session, and one the server lets in as a guest, has no keys:
nothing is signed or encrypted and no signature is checked.  A guest is taken
only when the caller asked for it (`SMB_CLIENT_GUEST`), so that the password
of a real account is never silently turned into a guest; encryption asked of
such a session ends it.  A session with keys signs every request and checks
every answer, and with 3.x encrypts all of it when the server or the client
(`SMB_CLIENT_ENCRYPT`) asks; a client that asks and finds no common cipher ends
the connection before it sends the sign-in.

Credits pay for requests.  A connection starts with one and message id 0; each
request asks for what the client lacks to 512 and takes as many ids as it
costs (one, or one per started 64 KiB of data).  An interim answer
(`STATUS_PENDING`) gives credits and leaves the request on its way.  With no
free credit and nothing on its way no request could ever go again, so the
connection ends.

A compound needs a credit for each of its messages at once.  When the free
credits cannot pay one while nothing is on its way, the request waits with
`EAGAIN` and the engine sends an ECHO of its own, which asks the server for
more.  If after its answer there are still fewer than four, the most of any
compound, the connection ends (`SMB_FAILURE_PROTOCOL`) rather than let the
request wait for good.

Only two functions change the credits and the tables of requests: the one that
queues a request and the one that takes a message.  Every message is matched
to a request on its way, of the same command and, in a compound, in its order,
before anything of it is used.

| Limit | Value | Beyond it |
| --- | --- | --- |
| a received frame before the session is ready | 128 KiB | the connection ends |
| a received frame after | 1 MiB and 64 KiB | the connection ends |
| room of the receive buffer | grows to twice what arrived, at most the frame | -- |
| requests on their way and handles waiting to be closed | 128 together | `EAGAIN` |
| credits counted | 8192 | the rest is not used |
| unsent bytes | 4 MiB | `EAGAIN` for a new request |
| largest read or write | the server's, at most 1 MiB, 64 KiB without large MTU | -- |
| a security token or negotiate blob | 16 KiB | the connection ends |
| negotiate contexts | 32 | the connection ends |

## Trees, the check of the negotiation and LOGOFF

A tree is a share of the host: a disk, a pipe (`IPC$`) or a printer.  At most
32 are held at once, counting those on their way.  The reply tells whether
the share is a disk or a pipe, is part of DFS, asks for encryption, and what
access it gives at most; every request sent in a tree that asks for
encryption is encrypted, and such a share is refused with
`STATUS_ACCESS_DENIED` when the session has no key or no cipher.  A tree
being left takes no more requests and its place is free once the server has
answered, whatever it says.

The NEGOTIATE of 3.0 and 3.0.2, and of 2.1 when 3.x was offered, is not
protected by a hash, so an attacker could have changed it.  When the session
has keys, the first tree is therefore followed, inside it, by a signed
`FSCTL_VALIDATE_NEGOTIATE_INFO` with what the client sent, and its answer
must repeat the server's capabilities, id, security mode and dialect before
the tree is reported.  Until then no other tree is asked for.  A server that
does not know the request (any error but `STATUS_ACCESS_DENIED`) is
believed, since the signature shows that it has the session's key.

The header of an answer sent after an interim one carries an AsyncId where
the tree id would be, so a `TREE_CONNECT` answered that way names no tree and
only that request fails; a tree id of an ordinary answer is taken as the
server gives it.

LOGOFF is the last request: once it is queued no other is taken, and after
its answer the connection has ended.

## Requests on files

A handle is what a CREATE gives.  It belongs to the tree the CREATE was sent
in (the answer sent after an interim one names no tree), every request on it is
sent in that tree, and a tree being left takes none; the server closes the
handles of a tree with it.

| Request | What is sent and taken |
| --- | --- |
| CREATE | opens a file or a folder, or with `SMB_OPEN_NEW` makes one whose name must be free.  Reading and writing ask for their rights; others may read, write and delete; no oplock; a folder is only read.  The reply holds the handle and the facts |
| CLOSE | closes and asks for the facts the file was left with |
| QUERY_INFO | the facts of the open file (FileAllInformation, without the reparse tag), alone and answered as a look (`smb_client_look_handle`); it answers also when the name is gone |
| READ, WRITE | one request carries at most the server's maximum, 1 MiB, 64 KiB without large MTU, and what the credits pay; `*size` says how much.  While others are on their way, a request the credits pay less than 256 KiB of (or all of it, when it is smaller) waits with `EAGAIN`, so that a transfer is not cut into small pieces.  A place beyond 2^63 is refused |
| FLUSH | asks the server to put what was written on its disk |
| SET_INFO | the size first (FileEndOfFileInformation), then the times and attributes (FileBasicInformation); both make one compound of related messages, which needs two credits.  What is not set is sent as 0, which keeps it; the creation and change times are never set |
| IOCTL | a message into a named pipe and its answer in one request (`FSCTL_PIPE_TRANSCEIVE`), each at most 64 KiB; what does not fit the room asked for stays in the pipe and is read with READ |

The end of a file is a success: a READ past it, and one that gives no byte,
set `end`; a READ that gives fewer bytes than asked does not.  A READ or an
IOCTL cut to the room asked for (`STATUS_BUFFER_OVERFLOW`) is a success with
`more` set.  A WRITE says how many bytes it wrote, which may be fewer than
were sent.  An answer whose fields do not fit, that holds more than was asked,
or says that a WRITE wrote nothing or more than was sent, fails only its
request with `EPROTO`.  The bytes of a reply stay in the received frame until
the next answer is taken.

## Names in one round trip

A request that names a path is one compound of related messages: a CREATE that
opens the name, what is asked of it on the handle of the CREATE, and a CLOSE.
A link is opened itself and never followed (`FILE_OPEN_REPARSE_POINT`).

| Request | The CREATE asks for | Then |
| --- | --- | --- |
| look | reading of the attributes | QUERY_INFO of FileAllInformation and of FileAttributeTagInformation, CLOSE |
| set_path | writing of the attributes; of the data too, and a file, when the size changes | SET_INFO of the size, then of the times and attributes, CLOSE |
| remove | deleting; the kind the caller says, a folder or a file | SET_INFO of FileDispositionInformation, CLOSE |
| rename | deleting | SET_INFO of FileRenameInformation, CLOSE |
| space | the top of the share as a folder | QUERY_INFO of FileFsFullSizeInformation, CLOSE |

The top of the share (`""`) can be looked at, changed and listed, not removed
or renamed.  DELETE_ON_CLOSE is not used, so that a folder that is not empty is
refused instead of staying behind a success.  `replace` asks for a rename to
take over what has the new name; what may be replaced is the server's choice,
and Samba replaces an empty folder with a folder.

The status of a request is that of the first message that failed; the server
spreads the failure of a CREATE to every message after it.  A CLOSE that alone
is refused after the rest succeeded leaves the request a success: its handle
stays open and the engine closes it with a CLOSE of its own.  A removal is done
when the server closes the handle, so in that case the name may stay until then,
which a new listing shows.  A connection that ends before the answer gives no
reply, and what happened is unknown.  When a change of both the size and the
times fails, the size may already have been changed, and the times may have
changed when the size was refused; a caller that needs an order sends two
requests.

A look takes the size, the times, the attributes, the links and the id of the
file.  A reparse point whose tag cannot be read is shown as neither a file nor
a folder (`SMB_KIND_OTHER`), so that nothing opens it as its contents; one
with the tag of a link, a junction or an NFS special file is that too, others
(deduplication, for one) are what their attributes say.

## Listing

`smb_client_list` opens a folder and asks for its first entries
(FileIdBothDirectoryInformation, all names) in one compound of CREATE and
QUERY_DIRECTORY; `smb_client_list_next` reads on with the handle until the
reply sets `end`.  The handle is the caller's to close, also when the listing
itself failed.  One request asks for up to 256 KiB when the server takes large
requests and five credits are free, else for 64 KiB.

`smb_list_entry` reads one entry at a time from the bytes of a reply.  It checks
that the next entry and the name lie within them, gives `EPROTO` for what does
not fit, and leaves out `.` and `..` (also when the private use characters spell
them) and every name a file here cannot have, which it counts in `*skipped`.

## Giving a request up

`smb_client_cancel` sends one CANCEL for a request on its way: for the message
the server said it is pending, else for the first one not yet answered.  A
CANCEL takes no credit and no message id and has no answer; it carries the
message id of the request, and after an interim answer the ASYNC flag and the
AsyncId, else the tree.  It is encrypted as the request was, else signed.  The
answer of the request still comes, with `STATUS_CANCELLED` or with whatever
the server did before the CANCEL reached it.

`smb_client_abandon` does the same and gives no reply.  The request keeps its
place until the server answers, since its message id is still in use.  A
handle that such a request opened, or one a request opened and nobody is told
of, goes on a list; the engine sends its CLOSE as soon as a credit pays for it
and takes nothing from that answer.  The list and the requests on their way
together are at most 128, so the list cannot overflow.  A handle whose tree is
being left is forgotten.  A tree connect and a LOGOFF cannot be abandoned.
An id that is unknown or already answered does nothing.

## The list of shares

A server's shares are asked of its `srvsvc` interface with DCE/RPC on the
named pipe of the same name in `IPC$` (MS-SRVS NetrShareEnum at level 1,
MS-RPCE, C706).  `smb-rpc.[ch]` is a codec of its own that does no I/O: it
writes the two requests and reads their answers.  The caller connects `IPC$`,
opens `srvsvc` for reading and writing, sends `smb_rpc_bind` with
`smb_client_transact`, gives what comes to `smb_rpc_answer_add`, reading the
pipe with `smb_client_read` while it answers `EAGAIN`, checks it with
`smb_rpc_bind_check`, sends `smb_rpc_share_enum` the same way and takes the
shares with `smb_rpc_share` from 0 to `ENOENT`.

The PDUs are version 5.0, little endian, without authentication: the SMB
session has authenticated already.  Only the bind of the interface
(`4b324fc8-1670-01d3-1278-5a47bf6ee188` 3.0 with NDR 2.0) and the one call are
written.  An answer is at most 1 MiB in at most 1024 fragments, a list at most
4096 shares; the room kept for an answer follows the bytes that arrived, never
a length the server told.  A list is given out only when all of it reads, to
its return value, so that a cut answer is never taken for a short list; the
status `ERROR_MORE_DATA` keeps what came, `ERROR_ACCESS_DENIED` and a fault
that refuses are `EACCES`.

A share's type keeps its kind (disk, printer, device, pipe); a special share,
and one whose name ends in `$`, is marked hidden.  A share whose name a file
here cannot have is left out; a comment is cut at a character when it does not
fit, and a broken unit of UTF-16 reads as U+FFFD.  A server may list shares
that the account cannot open, a guest included, and may refuse the call; the
caller then takes a share's name typed by hand.

## What a bad server gets

| What the server does | What happens |
| --- | --- |
| a wrong or missing signature, an unencrypted answer to an encrypted request, a frame whose tag does not check, a 3.1.1 negotiation changed on the way | the connection ends: `SMB_FAILURE_SIGNATURE` |
| makes a guest or anonymous session the caller did not ask for | `SMB_FAILURE_GUEST` |
| asks a session without keys to encrypt | `SMB_FAILURE_ENCRYPTION` |
| lowers the dialect, answers the check of the negotiation with other values or refuses it with `STATUS_ACCESS_DENIED` | `SMB_FAILURE_DOWNGRADE` |
| a dialect or cipher not offered, contexts twice or missing, a sign-in without end, no credit with nothing on its way, a length, place or chain that does not fit, an answer to no request or of another command or session, a tree id twice, an interim answer without the ASYNC flag | `SMB_FAILURE_PROTOCOL` |
| ends or forgets the session | `SMB_FAILURE_ENDED` with its status |
| a `TREE_CONNECT` answer too short, of an unknown kind of share, or sent after an interim one | only that request fails, with `EPROTO` |
| an answer of a request on files, on a path or of a listing whose body does not fit, with more bytes than asked, a count of a WRITE that is 0 or more than sent, or facts too short or of an impossible allocation unit | only that request fails, with `EPROTO` |
| an entry of a listing that does not fit its bytes | `smb_list_entry` gives `EPROTO` |
| an answer of the list of shares that does not fit, is cut, or goes past its limits | `smb_rpc_answer_add` or `smb_rpc_share` gives `EPROTO` |
| too few credits for a compound, also after being asked for more | `SMB_FAILURE_PROTOCOL` |

## What a Samba server does

Seen with Samba 4.22 as the server; `tests/smb-samba-host-test.sh` runs a
Samba of its own and checks these.  None of them has been checked with Windows.

| Situation | What happens |
| --- | --- |
| a `replace` rename onto a file that anyone has open, this connection too | `STATUS_ACCESS_DENIED`; both files stay as they were |
| a name replaced over and over while others open it | a reader never sees mixed or short content, but an open of the name that is always there can once give `STATUS_OBJECT_NAME_NOT_FOUND` |
| a removal of a file that another has open | a success; the name stays until the last handle closes, listed, and a look or an open gets `STATUS_DELETE_PENDING` |
| the file or folder of such a removal cannot be deleted at the last close (its parent made read-only, a file made in the folder) | it stays although the removal was a success; only the one who closes it last gets the error |
| a rename of a folder that holds an open file | `STATUS_ACCESS_DENIED` |
| a WRITE that fills the disk | `STATUS_DISK_FULL`, and the start of that request may already be written and the file longer |
| a listing of a folder with links | a link is listed as what it leads to; one that leads nowhere or out of the share is not listed.  A look is of the link itself, so a caller looks before it goes into or removes a listed folder |
| a removal of a folder that looks empty (only links that are not listed, or files the share hides) | `STATUS_DIRECTORY_NOT_EMPTY` |
