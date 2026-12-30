# SMB client

Status: design; the wire, names, statuses, keys and signatures are in the tree,
the connection engine is not written yet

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
| Interface | `smb-client.h` | the connection, its requests and its replies (declared; the engine behind it is to come) |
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
the signing key is always its first 16 bytes.  The session key of NTLM is 16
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
