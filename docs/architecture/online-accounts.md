# External online accounts

This document records the design of the accounts a user registers once with a
service (Microsoft, Google and Apple) so that mail, calendar and storage
programs can use them, and of the per-user store of named secrets.

State of the tree: the public headers, the protocol module
(`userland/desktop/accountd/protocol.c`), the library's side
(`userland/desktop/libkeiland/online-account/`), the daemon and the page in
Settings exist. The daemon keeps the named secrets, lists the accounts,
changes an account's uses, removes an account, gives the Apple app password,
and gives and renews the tokens of Microsoft and Google accounts. It signs in
to Microsoft, Google and Apple; a service whose client identifier is not set is
not offered. Sign-in has been tested against a stand-in service only. On a
system without the daemon the library's calls answer `ENOTSUP`.

## Scope

Four services: Microsoft work or school (Exchange Online, OneDrive for
Business), Microsoft personal (Outlook.com, OneDrive), Google and Apple
Account. Microsoft's data is reached through Microsoft Graph. Exchange servers
installed on premises, national clouds, the services' data itself and general
IMAP accounts are outside it. On other operating systems libkeiland answers
`ENOTSUP`.

Settings, Welcome and Mail show the four as `Entra ID (Azure AD)`, `Microsoft
Account`, `Google Account` and `Apple Account`. A Microsoft account is one
choice for its mail, its calendar and its OneDrive together.

## The shape

One daemon, `accountd` (`/usr/sbin/accountd`), holds every secret. A program
talks to it through libkeiland over `/run/accountd.sock` and receives only
short-lived access tokens.

```
 Settings, Welcome ----+
 Mail, Calendar -------+ libkeiland   +- store (_account) ---------------+
 sync daemons ---------+------------->| secrets, files, cache, protocol  |
 compositor (notices) -+   socket     +-------+--------------------------+
                                              | one job's descriptor and
                                              | only the secrets it needs
                                      +- net (_accountnet) -------------+
 starting process (root)              | parent: forks one child per job |
 only sets up, forks and waits        | child: HTTPS, JSON, loopback    |
                                      +-------+-------------------------+
                                              v  the services' servers
```

The daemon is not part of the compositor, because synchronizing programs must
work when there is no screen, and a refresh token held by a process of the
same user could be read by that user's other programs. It is not one process,
because the bytes of outside servers (TLS, HTTP, JSON, IMAP) must not be
parsed in the process that holds every user's secrets. The net child's
connections and HTTP are `libonline`'s `tls.c` and `http.c`
([online-sync.md](online-sync.md)), and it follows no redirect.

| Process | User | Holds | Never does |
| --- | --- | --- | --- |
| starting process | root | the key, only during setup | after setup it only waits for its children; it takes no input |
| store | `_account` (82) | the listening socket, the machine key, each user's file, the access token cache (memory only), every connection | it has no network code and does not parse a server's reply |
| net parent | `_accountnet` (83) | the channel to the store | it sees no secret; it passes a job's descriptor to a child |
| net child | `_accountnet` | one job's secret (a refresh token, a code or a password) | it stores nothing, logs no value and ends after one job |

The net side is forked before the key is read, so the key is never in its
memory. Each child closes every descriptor but its job's and the standard
three. The store holds the only write end of a pipe whose read end the net
parent watches, so the net parent and its children end when the store does,
even if the starting process is not there to end them. The starting process
likewise holds the only write end of a pipe whose read end both the store and
the net parent watch, so all remaining processes end if the starting process
ends unexpectedly. A job has a time limit (60 seconds; 970 for a sign-in,
whose page waits 15 minutes), and at most 8 jobs run at once, 4 for one user.

## What is protected

The other programs of the same user are not an adversary. They can receive the
access token of every use that is turned on, the Apple app password and the
named secrets. What they cannot receive is the refresh token of Microsoft and
Google, which is the improvement over a plain file.

| Thing | How long it works | Other users | Programs of the same user | While locked or logged out | Stolen disk or root |
| --- | --- | --- | --- | --- | --- |
| Microsoft and Google refresh token | 90 days to 6 months, extended by use | not given | **not given** | not given | readable |
| Microsoft and Google access token | about 1 hour; one given out works until it expires, even after revocation | not given | given; with any use on, it works for **every use that is on** | given if a process of that user runs | the cache is memory only (but for swap) |
| Apple app password | **until revoked**; all of mail and calendar | not given | given | given if a process of that user runs | readable |
| Named secrets (for example mail or remote desktop passwords) | as the server allows | not given | given to whoever knows the label | given if a process of that user runs | readable |
| The list of accounts (addresses, services) | | not given | given | given if a process of that user runs | readable |

"Not given" rests on the peer's effective user id on the socket and on files
only `_account` can read. A file whose user id or name does not match the
asker is not opened, so a reused id or name does not inherit secrets.

The switch for a use is the user's choice, not a protection: a token of one use
that is on can read the data of the other uses that are on, and a token handed
out before a use was turned off works until it expires.

The key is 32 random bytes made at the first start, the same whatever way the
user logs in, so that a PIN, a security key, automatic login and programs that
run before login work. The disk is not encrypted, so a stolen disk gives up
the key and the files; the service can revoke its tokens.

## Who may use it

Every connection with the same effective user id is treated the same. Only
user id 0 and ids of 1000 and above are accepted. A use that the user has not
turned on is refused. The management requests (sign in, change the uses,
remove) are also open to every program of that user. There is no permission
prompt and no list of programs. A connection that starts sending a frame must
complete it within 30 seconds or the store closes it; an idle connection
waiting between frames stays open.

## Public interface

- `<keiland/keiland_secret.h>`: `kl_secret_save`, `kl_secret_load` and
  `kl_secret_erase`, synchronous calls that wait up to 5 seconds. A program
  falls back to another way of storing secrets only on `ENOTSUP`.
- `<keiland/keiland_online_account.h>`: an asynchronous handle. Requests
  return at once; answers are taken with `kl_online_accounts_take` after the
  program is woken by `notify`, or waited for with
  `kl_online_accounts_wait`. The header states the contract and how a mail,
  calendar or storage program uses it.

The protocol between the library and the daemon is private
(`userland/desktop/accountd/protocol.h`): frames of a 12-byte header and
tagged items, at most 64 KiB, with every item checked for its type, limit and
the set each operation takes. A peer of another version is closed.

## The library's side

Each handle has one thread of the library's own that holds the connection. It
alone queues answers and calls `notify`, so nothing calls `notify` after
`kl_online_accounts_close` has joined it. A request checks its arguments
against the protocol's limits, waits in one of 64 slots and is sent when there
is a connection; one that waits 5 seconds without a connection ends with
`KL_ONLINE_FAILED`. A lost connection is told once (`KL_ONLINE_ANSWER_LOST`),
drops every request waiting on it and is made again after 1, 2, 4, ... up to
60 seconds. After that, or after a list that failed for want of a connection,
a program that had listed gets one `CHANGED` when a connection is made. A frame that
is not a possible answer loses the connection. Each answer is one allocation,
wiped when it is freed.

The named secrets connect for each call and give up after 5 seconds. Without
the socket and `/usr/sbin/accountd` both calls answer `ENOTSUP`.
`KL_ACCOUNTD_SOCKET` (an absolute path of 100 bytes at most, ignored when the
real and effective users differ) names another socket;
`tests/accountd-fake.c` serves the protocol on one. Before sending any bytes
on a new connection, the library checks the listening peer's effective user id
(`getpeereid` on zedBSD): only user id 0 is accepted on the default socket,
and on a socket named by `KL_ACCOUNTD_SOCKET` the caller's own effective user
id is accepted as well.

## Opening the sign-in from another program

Only Settings signs in. A program that wants the user to add an account starts
`settings cloud add SERVICE`, where `SERVICE` is `microsoft-work`,
`microsoft-personal`, `google` or `apple`. Settings shows its
Online Accounts page (`cloud` on the command line and in the code) and,
once the list of the accounts is in, the popup that adds an account of that
service; a Settings already running takes the request over and comes to the
front. A popup already open is left as it is, and a service the system cannot
add gets only the page. The program learns of the new account from the list of
the accounts.

## Signing in

Microsoft and Google accounts are signed in on the service's own page, in the
system's browser, with the authorization code flow and PKCE (RFC 8252, RFC
7636).

### The flow

The net child makes the PKCE verifier, the state and the nonce, listens on a
free port of 127.0.0.1 (and of ::1 when it can), and passes the page's URL
through the store to the program that asked, which opens it in the browser.
When the browser comes back, the child answers it with a short page, stops
listening and then exchanges the code for tokens.

### What the listener accepts

Anyone on the machine can reach the port. Only a `GET` of the sign-in's own
path, with a `Host` that names this port, this sign-in's state and a code or an
error, is taken. Anything else is answered 404 and the wait goes on. At most 8
connections are read at once; when all are taken, the oldest is closed.

### Who signed in

A Microsoft user is named by the tenant and object numbers (`tid.oid`) and a
Google user by `sub`. Accounts are never compared by address, which a service
may change or give to someone else. The id_token's signature is not checked,
because the token is read from the token endpoint over a verified TLS
connection (OpenID Connect Core 3.1.3.7); its client identifier and nonce are.

### Uses

Only the uses the service granted are turned on. A sign-in that asked for uses
and was granted none counts as declined, and changes nothing. A use whose
scope was granted before is turned on again without a page. Adding any other
use opens the page again, with the scopes of every use that is to be on.

### How a sign-in ends

| Result | When |
| --- | --- |
| `KL_ONLINE_OK` | the account is saved |
| `KL_ONLINE_SERVER` | `server_error` or `temporarily_unavailable` (retry after 60 seconds), or the service's replies cannot be used |
| `KL_ONLINE_OFFLINE` | the service could not be reached |
| `KL_ONLINE_POLICY` | Microsoft code 53000, 53001, 53002, 53003, 50005, 50097, 50131, 530032 or 50105, or `admin_policy_enforced` or `org_internal` |
| `KL_ONLINE_ADMIN` | Microsoft code 65001, 90094 or 90095, or `consent_required` |
| `KL_ONLINE_DECLINED` | Microsoft code 65004, `access_denied`, or none of the asked uses granted |
| `KL_ONLINE_NOT_SET_UP` | no client identifier, Microsoft code 700016, or `invalid_client`, `unauthorized_client` or `redirect_uri_mismatch` |
| `KL_ONLINE_EXPIRED` | the page did not come back within 15 minutes |
| `KL_ONLINE_CANCELLED` | the program cancelled it |
| `KL_ONLINE_OTHER_ACCOUNT` | an account was signed in again as another user |
| `KL_ONLINE_GONE` | the account to sign in again is no longer there |
| `KL_ONLINE_FULL` | no room for another account |
| `KL_ONLINE_FAILED` | anything else |

A code is looked at before the word it comes with, except that `server_error`,
`temporarily_unavailable` and the two policy words decide whatever code they
carry. Codes and words only choose the sentence that is shown; no refusal
changes an account.

### Administrator approval

Only Microsoft work or school has a page on which an organization's
administrator approves the program. Its URL comes with the page to open and
with a `KL_ONLINE_ADMIN` end, so that the user can send it on.

### Removing an account

Removing deletes only what this machine holds. The permission given at the
service is left in place: revoking it at Google would also stop the same user's
other machines.

### Testing

The services' hosts and paths are a table compiled into the daemon. A test
replaces the service only by linking another table file in its place; the
product has no option, file or environment variable for it.

## Handing out a token

1. The use and the account's state are checked first.
2. There is one token per account, used for every use. A cached token is
   given while more than 5 minutes remain, measured by both the monotonic and
   the real clock, whichever cuts first.
3. Otherwise one refresh runs for the account and every request for it waits
   for its result.
4. A new refresh token in the reply is saved **before** the access token is
   handed out. If saving fails, the access token is still given and the refresh
   token is kept in memory until the next refresh saves it.
5. After a failure the same answer is repeated for a while (5 seconds when
   the service cannot be reached, its own waiting time when it asks to wait),
   without asking the service again.
6. Each token has a serial number that starts at a random value. A program
   whose token is refused passes its serial; only the current one causes a
   refresh. A second refusal of a new token within 5 minutes is answered as a
   server failure and does not change the account's state.
7. Each account has a version, raised when it is signed in again, its uses
   change or it is removed. A result from an older version is dropped, so an
   old refresh cannot overwrite a new sign-in.

Apple has no refresh: the stored app password and user name are returned as
they are.
