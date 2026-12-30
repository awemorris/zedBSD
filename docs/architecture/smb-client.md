# SMB client

Status: the wire, names, statuses, keys, signatures, the session with its
trees, ECHO and LOGOFF are in the tree; files are not written yet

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
| Interface | `smb-client.h` | the connection, its requests and its replies (those of files are declared, not yet written) |
| Connection | `smb-client.c`, `smb-client-private.h` | frames, credits, message ids, the requests on their way |
| Session | `smb-session.c` | NEGOTIATE, the sign-in, trees, the check of the negotiation, ECHO, LOGOFF |
| Wire | `smb-wire.[ch]` | little endian integers, the header of a message, the checks of places told by the server |
| Names | `smb-name.[ch]` | paths and names between UTF-8 and UTF-16LE, and FILETIME |
| Statuses | `smb-status.c` | NTSTATUS to errno and to a name |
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

The derivation is 256 bits long with the ciphers of 256 bits and 128 otherwise;
the signing key is always its first 16 bytes.  MS-SMB2 gives the length of 256
bits for those ciphers without saying how it applies to the signing key; the
client reads it as written above.  The session key of NTLM is 16
bytes, so it is also the full session key that 3.1.1 takes for the ciphers of
256 bits (MS-SMB2 3.2.5.3.1); a sign-in with a longer key would have to pass
all of it.  With 2.1 the session key signs
and there is no encryption.  A signature is HMAC-SHA256, AES-CMAC or AES-GMAC
of the whole message with the signature field zero.  Every request of a
session with keys is signed unless it is encrypted, and every answer of such a
session must be signed, except interim ones, unsolicited ones and those that
were decrypted; a wrong or missing signature ends the connection.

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

Only two functions change the credits and the tables of requests: the one that
queues a request and the one that takes a message.  Every message is matched
to a request on its way, of the same command and, in a compound, in its order,
before anything of it is used.

| Limit | Value | Beyond it |
| --- | --- | --- |
| a received frame before the session is ready | 128 KiB | the connection ends |
| a received frame after | 1 MiB and 64 KiB | the connection ends |
| room of the receive buffer | grows to twice what arrived, at most the frame | -- |
| requests on their way | 128 | `EAGAIN` |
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
