# Security keys and account sign-in: the programs and the library

Status: design and map of the current implementation

Read this before adding anything that signs a person in or that talks to a
security key. It says what already works, the rules, and which interface a new
program uses. The protocol of each sign-in style is described in
[Security](security.md#login-authentication), the device nodes in
[Security keys and smart card readers](../specs/security-keys.md).

In one paragraph: the sign-in data of an account (its PIN, its security keys
and how it may sign in) is in one root-only file, `/etc/passkey`.
`/usr/sbin/passkey`, with its security key part `passkey-fido2`, is what checks
a PIN, a security key or a recovery code against it. Applications and web pages that use a security key for their own
accounts (WebAuthn) take a different path, through the compositor's dialog,
and have nothing to do with `/etc/passkey`.

## What works today

Everything about an account's keys and PIN is in the desktop's Settings, the
login screen and the lock screen. A new feature that needs a registered key uses
these registrations; it does not add its own screen for registering one.

| Task | Where |
| --- | --- |
| Set or change the account's PIN | Settings → Sign-in → **PIN**; the compositor's card asks for the secrets |
| Register or remove a security key (up to five) | Settings → Sign-in → **Security keys** → Add Key, Remove |
| Set or change the key's own PIN, or reset the key | The same card → Change PIN, Reset Key; Add Key offers a first PIN to a key without one |
| Choose what a key asks: PIN and touch, touch only, or neither to unlock | Settings → Sign-in → **Sign in with a security key** |
| Turn the password, the PIN and the security key on or off for the login and lock screens | Settings → Users → **Sign-in Methods** |
| Log in or unlock with the PIN or a key | The login screen and the lock screen |
| Run a command as another user with the PIN or a key instead of the password | [`sudo --passkey`](../../userland/base/sudo/sudo.1) in a terminal; an account without a password needs no option, and `sudo -S` takes its PIN on standard input |
| Register or sign in at a web site with a key | The Browser App; the compositor shows the dialog |
| Look at a key, set its PIN, list or delete the credentials it keeps | [`fidoctl`](../../userland/base/fidoctl/fidoctl.1) in a terminal |

## Rules

| Rule | Why |
| --- | --- |
| An account's PIN, security keys and sign-in choices are in `/etc/passkey` and nowhere else (its password is in `/etc/shadow`). A program that needs to authenticate an account uses these registrations; it keeps no registration and no setting of its own. | The file is root's, is changed only under the shared account lock, and removing an account, or resetting its password through account administration, removes the account's lines. A second store would be reached by none of that. |
| A caller never checks a PIN or a key itself. It sends a request to `passkey` and gets `ok` or `fail`. | The hashes and public keys are readable by root only. The desktop never sees them. |
| The public key that an answer is checked against comes from the account's record, never from the answer. | What has to be proven is possession of a key that this account registered, not of whatever key is present. |
| The process that talks to a key is not the process that judges the answer. The device helper runs as `_passkey` in an empty root directory, is handed the open device nodes, and returns bytes; `passkey-fido2` makes the challenge and checks them. | A device's messages are parsed without root privilege. |
| A key's device node belongs to root, and to the session's user while a graphical session runs. The login screen is never given it. | Whoever opens a node can ask the key to sign. |
| While `passkey-fido2` uses the keys it claims them. | No other program can send a key a request that the user's touch would answer. |
| A key's PIN is sent to one key only. | A key that does not know the PIN counts it as a wrong try. |
| A registration takes exactly one key being present. A USB key currently held by another program is not counted; if another card is lying on an NFC reader at that time, that card is registered. | A second device cannot slip in its own credential; keep only the key to be registered connected and clear the NFC reader. |
| The login screen and the lock screen are different requests (`login` and `unlock`), and `sessiond` chooses which. An unlock is always of the session's own user. On an NFC reader, being there is the touch: a card already lying on the reader can answer a login with nobody doing anything (`sudo`'s request, `auth-fido2 NAME sudo`, takes only a card that arrives after the reader was empty). With that said, a login always asks for a touch; an unlock may go without one only if the account chose so, and the compositor sends `UNLOCK` only after the lock screen's swipe (`sessiond` does not see pointer or touch input). | The compositor of a session runs as its user, so it must not be able to name another account. |
| The login and lock screens always accept the password or a security key: the methods cannot be only the PIN. An account without a password (`*passkey`) is never offered the password: it is offered the methods it chose of those it has, or all it has when it has none of them (a PIN alone is then enough), and always its recovery code. | The methods can never shut an account out of the screens. |
| Changing the registered keys, how a key signs in or the sign-in methods asks for the account's password. A key reset asks for it too; setting or changing only the key's own PIN does not. A change of the account's PIN from the desktop is confirmed by `sessiond` ([Changing the PIN from the desktop](security.md#changing-the-pin-from-the-desktop)). | A reset erases the key and this machine's records of it. The key's PIN is checked by the key itself. |
| The account's sign-in methods never turn the password off outside the login and lock screens: the console login, `su`, `sudo`, `passwd` and SSH take it whatever the methods are. `sudo --passkey` uses the PIN or a key only when the methods have it, and takes the password whenever neither signs in. An account without a password has none to take: `sudo` asks its PIN or a key without the option, and fails when neither signs in. | The PIN and the key are conveniences for the person at the machine, and the password is the way back in when they are lost. |
| An application never gets a key's PIN. The compositor shows its own dialog. | A program cannot cover that dialog or type into it. |
| The relying party of account sign-in is `zedbsd.login`. | It cannot collide with a web site's. |

## A new program wants to use a security key

First decide what the program wants to prove, and to whom.

| The program wants to | Use | Do not use |
| --- | --- | --- |
| Know that a person is the owner of an account on this machine (a sign-in, an unlock, any check of that kind) | A request to `/usr/sbin/passkey` from a root process ([the request](security.md#the-request)). `sessiond` is the caller for the screens. | `kl_security_key_*`, the compositor's dialog, `fidoctl`, `libpasskey`, a parser of `/etc/passkey`, a registration of its own |
| Sign in or register at a web site or service, for an application or a web page (FIDO2, WebAuthn) | `libkeiland`'s [`<keiland/keiland_security_key.h>`](../../include/libc/keiland/keiland_security_key.h) | `libpasskey` or the device nodes, `passkey`, `/etc/passkey` |
| Show or change the account's PIN, keys or sign-in methods from the desktop | The `kl_system_account_*` calls, which go through the compositor and `sessiond` to `passkey` (what Settings does) | Writing `/etc/passkey`; running `passkey` (an unprivileged program cannot) |
| Work on a key itself (information, its PIN, stored credentials) | `fidoctl`; from the desktop, the `kl_system_account_key_*` calls | |
| Be a new base program that speaks CTAP to a key for some other purpose | The source files of [`libpasskey`](#libpasskey) | Its own CTAP code |

A change of the PIN goes through `kl_system_account_change`, which takes no
secret from the application: the compositor asks for them in a card of its own
([Changing the PIN from the desktop](security.md#changing-the-pin-from-the-desktop)).

`passkey` also checks the
[recovery code](security.md#the-recovery-code) of an account without a password
(`auth NAME recovery CODE`). The console `login` and `passwd` ask an account
without a password for its PIN or recovery code, and `sessiond` takes the code
from the login and lock screens, which do not ask for it yet; `sudo` does not
take the code.

The console login, `su`, `sudo` and SSH are checks of the first row too.
`sudo` asks `passkey` for the PIN or a security key of the account when it is
given `--passkey`, or when the account has no password
([Security](security.md#sudo)). `login` asks `passkey` about the PIN or the
recovery code of an account without a password, and `passwd` likewise in place
of its current password. Otherwise, and the other
programs always, they check the password against `/etc/shadow` themselves (SSH also has
its own public keys), and take no PIN and no security key of the account. That
is what these programs do now, not a limit of `passkey`.

### Calling passkey from another root program

What the program has to decide:

| Question | What `passkey` gives |
| --- | --- |
| Which request asks for a key? | `auth-fido2 NAME login` follows the account's choice about the key's PIN and always asks a touch. `auth-fido2 NAME sudo` does the same and takes no card that already lay on an NFC reader; it is `sudo`'s. `auth NAME fido2` always asks the PIN and a touch. `auth-fido2 NAME unlock` may go without the touch, and is for the lock screen only. |
| May the account's sign-in methods refuse it? | They do. They are chosen for the login and lock screens, but every `auth` and `auth-fido2` request, a password's too, obeys them and may answer `fail style-off`; only `auth NAME recovery` does not, its code being none of the methods. A program that must take the password whatever they are checks it as `login` does, not through `passkey`. |
| Is the person who asks at this machine? | `passkey` does not know. It uses the keys of this machine, so a request made for a remote user (over SSH) asks whoever sits here to touch a key. A caller that must not do that refuses such a request itself. `sudo --passkey` does not refuse it; its manual says the key is this machine's. |
| Does the answer prove that somebody is here now? | Not with NFC: a card left on the reader counts as touched, except for `auth-fido2 NAME sudo`, which takes only a card that arrives while it waits. |
| May the caller hold the lock of the account files? | No. `passkey` takes that lock itself for every change, and to store a key's new signature count after a sign-in; it would wait for its own caller. |

What it has to know:

- `passkey` is mode 0500 and not set-user-ID, and it checks the real user ID.
  A set-user-ID program has to make its real user ID 0 before running it.
- It takes the whole request from standard input, and nothing from arguments or
  the environment. It reads to the end of the input before it starts: close the
  pipe after the request.
- It believes the account name it is given. The caller decides which account is
  asked about, from something it controls, and compares the user ID in the
  answer with that account's.
- The PIN and the keys sign in people's accounts only: user ID 1000 and up, the
  password not locked (`*passkey`, no password, is not locked:
  [security.md](security.md#what-each-operation-changes)) and the account not
  expired. For any other account, root
  included, the answer is `fail locked-account`.
- It counts no failures and adds no delay, and sets no time limit on a
  password or a PIN. `sessiond` does this for the screens; another caller has
  to do it itself.
- `status touch` lines come before the answer: show the user that the key waits.
  Start `passkey` in a process group of its own; `SIGTERM` to that group cancels
  a key's attempt.

### Using a key from an application

The calls are in `<keiland/keiland_security_key.h>`, on the thread that runs the
application:

1. `kl_security_key_capabilities`: go on only with `KL_SECURITY_KEY_AVAILABLE`.
2. Clear a `struct kl_security_key_request`, set its `size` and fill it in: the
   window, `KL_SECURITY_KEY_GET` or `_CREATE`, the relying party, the client data
   and the credentials.
3. `kl_security_key_start` returns at once. The dialog runs while the program
   runs `kl_app_dispatch`; the request's `notify` may only wake the program.
4. `kl_security_key_finished` gives 1 and the error once it ended;
   `kl_security_key_cancel` asks it to end.
5. After `KL_SECURITY_KEY_OK`, `kl_security_key_result` gives the answer, valid
   until `kl_security_key_destroy`. Destroy every operation before the
   application.

### The names

| Name | What it is |
| --- | --- |
| `passkey` | `/usr/sbin/passkey`, the root program that checks a PIN or password and keeps `/etc/passkey`. In this tree the word does not mean a WebAuthn passkey. |
| `passkey-fido2` | `/usr/libexec/passkey-fido2`, the security key part of `passkey`. Only `passkey` starts it. |
| `passkey-tpm` | `/usr/libexec/passkey-tpm`, the Secure PIN part of `passkey`: a PIN checked by the machine's security chip. Only `passkey` starts it. |
| `libpasskey` | C source files that speak CTAP2 and U2F and verify assertions. Not a program and not an installed library. |
| `libsecurity` | C source files that speak to a TPM 2.0 for `passkey-tpm`. Not a program and not an installed library. |
| `fidoctl` | `/usr/bin/fidoctl`, a command for a person to work with a key. |
| The compositor's engine | The part of the compositor that shows the dialog and speaks to a key for an application. |
| `kl_security_key_*` | The application's interface to that engine. It serves relying parties such as web sites. |
| `kl_system_account_*` | The interface for managing the signed-in user's own sign-in data. Two of its calls do not reach `passkey`: `kl_system_account_set_password` (`passwd`) and `kl_system_account_administer` (`account-admin`). |
| WebAuthn passkey | The web's name for a credential that the key keeps itself. `fidoctl list-credentials` shows them. |

## Common mistakes

- **Using the application interface to authenticate an account.** Its result
  is for a relying party that registered its own credential. It is not checked
  against `/etc/passkey`.
- **Mixing up the three PIN settings.**

  | Question | Decided by |
  | --- | --- |
  | Does the account have a sign-in PIN? | A `pin` line in `/etc/passkey` (four to six digits, checked by `passkey`), or a `tpm` line, a [Secure PIN](#the-secure-pins-parts) checked by the security chip. |
  | Does the security key have a PIN? | The key itself. It is set from Settings or `fidoctl`, has at least four characters, and the key counts wrong tries. |
  | Does a sign-in with the key ask for the key's PIN? | The account's `options` line (`key-pin`), chosen in Settings. |

- **Expecting an NFC reader in the application dialog.** Signing in to an
  account and `fidoctl` take keys on an NFC reader on zedBSD; the compositor's
  engine looks at USB keys only. The reader's node is the session user's all the
  same, which is how `fidoctl` opens it: the dialog's limit is what its engine
  looks for, not a permission, and is no reason for an application to open the
  node itself.
- **Linking against `libpasskey`.** There is no library file and no installed
  header; a program compiles the sources.
- **Assuming key sign-in exists everywhere.** See [Limits](#limits).

## How the parts fit

```text
login and lock screens        Settings                    application, web page
(compositor, unprivileged)    (user)                      (user)
   |                             | kl_system_account_*        | kl_security_key_*
   |                             v                            v
   |                          compositor (user) ........ its dialog and engine
   |  greeter's socket           |  control socket            |  (libpasskey)
   v                             v                            |
 sessiond (root) <---------------+                            |
   |  request on stdin, answer on stdout                      |
   v                                                          |
 /usr/sbin/passkey (root)         password, PIN, /etc/passkey |
   |  the same request, for security key operations           |
   v                                                          |
 /usr/libexec/passkey-fido2 (root)  challenge and check       |
   |  pipes; open device nodes                                |
   v                                                          |
 device helper (_passkey, chroot /var/empty)                  |
   |                                                          |
   v                                                          v
 security key: /dev/input/hidrawN (USB), /dev/smartcardN (NFC; not the dialog)
```

`fidoctl` opens the same nodes itself. Besides `sessiond`, the Remote Desktop
server (`rdpd`) and the setup of an RDP user in `sessiond` check a password
with `passkey`, so the account's sign-in methods apply to them too.
`sudo --passkey` (and `sudo` for an account without a password) also runs
`passkey`, with `enrolled` and then `auth` with the PIN or `auth-fido2 NAME
sudo`, for the account that ran it.

| Program | Runs as | Opens | Trusts |
| --- | --- | --- | --- |
| Compositor | `_greeter` on the login screen, the user in a session | In a session, the user's key nodes | Checks an application's request before showing it |
| [`sessiond`](../../userland/desktop/sessiond) | root | The counts of wrong PINs; gives the nodes to the session's user | The login screen for which account logs in; in a session the account is always the session's user |
| [`passkey`](../../userland/base/passkey/passkey.8) | root (real user ID 0) | `/etc/passkey`, `/etc/shadow`, `/var/db/passkey` | Its caller, for which account is meant |
| [`passkey-fido2`](../../userland/base/passkey-fido2/passkey-fido2.8) | root | `/etc/passkey`, the key and card nodes | Not the helper's bytes until they are checked against the record |
| [`passkey-tpm`](../../userland/base/passkey-tpm/passkey-tpm.8) | root | `/etc/passkey`, `/etc/shadow`, `/dev/securityN` | Not the helper's or the chip's word: the signature is checked against the record |
| Device helper, chip helper | `_passkey` (user ID 79) | Nothing by name; it is given the nodes and two pipes | Nothing from the device |
| [`fidoctl`](../../userland/base/fidoctl/fidoctl.1) | The invoking user | The key nodes that user may open | |
| [`sudo --passkey`](../../userland/base/sudo/sudo.1) | root (set-user-ID) | The controlling terminal, for the account's and the key's PIN | `passkey`'s answer about its own caller's account |
| `account-admin` | root (set-user-ID) | `/etc/passkey`, to give a new account the PIN typed in Settings and to remove an account's lines | |

## libpasskey

[`userland/base/libpasskey`](../../userland/base/libpasskey) is a set of
source files. It has no Makefile and no package: each program that uses it
names the files it needs in its own Makefile.

| Files | Contents | `passkey-fido2` | `fidoctl` | Compositor |
| --- | --- | --- | --- | --- |
| `cbor.c` | The CTAP2 canonical subset of CBOR, read strictly | yes | yes | yes |
| `crypto.h`, `crypto-openssl.c` | SHA-256, HMAC, random, P-256, AES, HKDF, wiping; on [`libcrypto`](../../userland/base/libcrypto), zedBSD's own library with OpenSSL's interface (no OpenSSL code) | yes | yes | yes |
| `ctap2.c`, `ctap2-private.h`, `pin.c` | CTAP2 commands and the PIN/UV protocols | yes | yes | yes |
| `ctap2-manage.c` | Credentials the key keeps: count, list, delete | | yes | |
| `u2f.c` | U2F (CTAP1) register and authenticate | | | yes |
| `hid.c` | CTAPHID over 64-byte reports | yes | yes | yes |
| `verify.c` | Checking an assertion; no device, no file | yes | yes | yes |
| `os.h`, `os-posix.c`, `descriptor.c` | Finding and opening key nodes | yes | yes | yes |
| `os-zedbsd.c`, `transport-nfc.c` | zedBSD's nodes and card slots; CTAP over ISO 7816 APDUs | yes | yes | zedBSD |
| `os-linux.c`, `os-freebsd.c`, `os-no-card.c` | The nodes of Linux and FreeBSD, which list no cards | | | Linux, FreeBSD |

`passkey-tpm` compiles `crypto.h` and `crypto-openssl.c` too. `/usr/sbin/passkey`
itself compiles none of the files: it checks passwords and hashed PINs with the C
library's `crypt()`.

### Call order

Open a transport, make a device of it, then send commands.

| Step | USB | NFC |
| --- | --- | --- |
| Find | `pk_os_list` | `pk_os_list_cards`; for a key tapped later, `pk_os_list_slots`, `pk_os_card_attach`, `pk_os_card_present`, `pk_os_card_event` |
| Open | `pk_os_open` (with or without claiming the key), `pk_hid_open` | `pk_os_card_open`, `pk_nfc_open`; an attached slot: `pk_os_card_select` |
| Make a transport | `pk_hid_transport` | `pk_nfc_transport` |
| Close | `pk_os_close` | `pk_os_card_close`, `pk_os_card_power_off` |

Then, on either transport:

1. `pk_device_init`, with the longest time a command may take.
2. `pk_ctap2_get_info`, `pk_ctap2_choose_protocol`.
3. If the operation needs the PIN, `pk_ctap2_pin_token` for the permission and
   relying party. `pk_ctap2_pin_state`, `pk_ctap2_set_pin` and
   `pk_ctap2_change_pin` manage the key's PIN.
4. `pk_ctap2_make_credential`, or `pk_ctap2_get_assertion` and, for further
   credentials, `pk_ctap2_get_next_assertion`. Also `pk_ctap2_selection` (a
   touch chooses a key) and `pk_ctap2_reset`.
5. Wipe the PIN and token (`pk_crypto_wipe`), close.

`pk_hid_cancel`, or the transport's `cancel`, stops a waiting USB command; the
NFC transport has no cancel. U2F takes the `struct pk_hid` directly:
`pk_u2f_register` and `pk_u2f_authenticate`, then `pk_u2f_credential` and
`pk_u2f_assertion` turn the answers into the forms CTAP2 gives.
`pk_verify_assertion` is separate: the process that holds the expected public
key calls it with the answer's bytes, the challenge's hash and the flags it
requires.

### Errors and memory

- Functions that can fail return 0 or an `errno` value. The CBOR writer
  keeps its first error instead of returning one (`cbor.h`).
- `EPROTO` from a CTAP2 call means the key answered with a status other than
  success; it is in the device's `last_status`, and `pk_ctap2_failure` says what
  it means for the PIN. `EBADMSG` is a malformed answer; other values come from
  the transport.
- `pk_verify_assertion` tells an unknown credential, a malformed record, another
  relying party, missing flags, a bad signature and a count that did not grow
  apart (the `PK_VERIFY_*` values of `verify.h`).
- The library allocates no memory of its own (`libcrypto`'s objects are freed in
  `crypto-openssl.c`). Every structure and buffer is the caller's. A transport
  and a device point at the caller's `struct pk_hid` or `struct pk_nfc`, which
  must live as long as they are used. The caller wipes secrets.

## The Secure PIN's parts

`passkey` hands `auth` with a Secure PIN, `enroll-tpm`, `make-line` and
`chip-state` to `passkey-tpm`, which signs in with a key's line, makes new keys
and their lines and tells what the chip is. The design is in
[Security](security.md#the-secure-pin).

```text
 /usr/sbin/passkey (root)           chooses by the account's line
   |  the same request, for a "tpm" line
   v
 /usr/libexec/passkey-tpm (root)    challenge, signature's check, /etc/passkey
   |  records of fixed length on two pipes; the open node
   v
 chip helper (_passkey, chroot /var/empty)    libsecurity
   |
   v
 /dev/securityN (the kernel: claim, list of commands, times)
   |
   v
 TPM 2.0
```

| Files of [`libsecurity`](../../userland/base/libsecurity) | Contents |
| --- | --- |
| `tpm2.h` | The whole interface, and the rules its functions keep |
| `tpm2-codec.c` | Bounded reading and writing, headers, what a response code means |
| `tpm2-template.c` | The two keys' forms, public parts and names, signatures |
| `tpm2-session.c` | Key derivation, encryption, the authorized session and its check |
| `tpm2-key.c` | The parent key, the signing key, the chip's count of wrong tries |
| `device.h`, `device-zedbsd.c` | The one function that reaches the chip, and `/dev/securityN` behind it. A test puts a simulator there. |

| Files of [`passkey-tpm`](../../userland/base/passkey-tpm) | Contents |
| --- | --- |
| `main.c` | The request and the sign-in: the challenge and the check of the signature (root) |
| `enroll.c` | `enroll-tpm` and `make-line`: a new key and its line (root) |
| `state.c` | `chip-state`: what the chip is and can do, within a short time (root) |
| `store.c` | The account, its line of `/etc/passkey` and the file, which is rewritten once, under the accounts' lock (root) |
| `helper.c` | The helper's process, its empty root and the pipes |
| `chip.c` | What the helper does with the claimed chip |
| `wire.c` | The pure parts: the value made from a PIN, the line, the records between the two processes |

Its manual page, [passkey-tpm(8)](../../userland/base/passkey-tpm/passkey-tpm.8),
has the requests, the answers and which failures count.

A program that wants to know who a person is still asks `passkey`: whether the
PIN is a hash or a key in the chip is decided by the account's line, and the
request `auth NAME pin PIN` is the same.

## Transports and systems

| | zedBSD | Linux | FreeBSD | Windows |
| --- | --- | --- | --- | --- |
| USB HID | `/dev/input/hidrawN`, claimed with `HIDRAW_GRAB` | `/dev/hidrawN`, no claim | `/dev/u2f/N` (`u2f(4)`), one open at a time | the system's |
| NFC reader | `/dev/smartcardN`, for account sign-in and `fidoctl`, where the kernel has the reader's driver (`CONFIG_DRIVER_USB_CCID`) | no | no | the system's; not verified |
| Account sign-in with a key | yes, where `passkey-fido2` is installed | no | no | does not apply |
| Applications and web pages | the compositor's engine | the same, under Keiland's compositor | the same, under Keiland's compositor | `webauthn.dll` |

Under another Wayland compositor on Linux, `kl_security_key_capabilities`
answers 0, and Android's layer answers "not supported". On Windows the system
shows its own dialog and offers its own authenticators and phones too
([`apps/libkeiland`](../../apps/libkeiland/README.md)). The Keiland builds for
Linux and FreeBSD build `passkey` under their own prefix for the password and
the PIN, without `passkey-fido2`, so a key's request answers `fail no-key`, and
without `passkey-tpm`, so there is no Secure PIN.

## What of CTAP is covered

- CTAP2: `authenticatorMakeCredential`, `GetAssertion`, `GetNextAssertion`,
  `GetInfo`, `ClientPIN` (PIN/UV protocols 1 and 2; a token with permissions
  on a CTAP 2.1 key, the older PIN token otherwise), `Reset`, `Selection`,
  and `CredentialManagement` (not its preview command).
- U2F: register and authenticate, in the compositor's engine only. A key
  without CTAP2 cannot sign in to an account.
- Algorithms: assertions are verified for ES256 only. An application's
  registration may ask the key for others; the library passes the key's answer
  on.
- Extensions: the library can send `credProtect`, which no program asks for
  now. The engine supports `appid` for signing in with old U2F registrations.
- Not supported: `hmac-secret` (PRF), `largeBlob` and other extensions,
  fingerprint enrollment, `authenticatorConfig`, Bluetooth keys, and a phone as
  an authenticator (except what Windows offers).
- Attestation is never verified.

## /etc/passkey

It holds the PIN hashes, the keys of Secure PINs, the registered security keys
with their signature counts, the hashes of the recovery codes, and each account's
options. `passkey` writes the PIN and the options, `passkey-tpm` the Secure PIN's
line, `passkey-fido2` the keys and counts, `account-admin` the PIN of a new
account that Settings adds and the removal of an account's lines. The format is in
[passkey(5)](../../userland/base/man/man5/passkey.5), the rules around it in
[Security](security.md#etcpasskey). The image installs it with mode 0600.

## Tests

- Scenarios run on a system:
  [the Sign-in page](../../tests/scenarios/apps/settings/security-keys.md),
  [sign-in methods](../../tests/scenarios/apps/settings/sign-in-methods.md) and
  [the lock screen's keypad](../../tests/scenarios/desktop/lock/key-keypad.md).
  The steps with a key need real hardware.
- [`tests/account-admin-timezone-host-test.sh`](../../tests/account-admin-timezone-host-test.sh)
  compiles the record code of `/etc/passkey`.
- [`tests/sudo-passkey-host-test.sh`](../../tests/sudo-passkey-host-test.sh)
  checks how `sudo --passkey` runs `passkey` and reads its answer, and how the
  device helper waits for a card that was lifted and held again.
- [`tests/passkey-secure-pin-host-test.sh`](../../tests/passkey-secure-pin-host-test.sh)
  runs `passkey` with `passkey-tpm` and a simulated chip; the
  `tests/passkey-tpm-*-host-test.sh` scripts test `passkey-tpm` and its parts.
- The tree has no other host test of `libpasskey`, of `passkey-fido2` or of the
  compositor's engine.

## Limits

- Sign-in to an account with a security key needs the `passkey-fido2` package in
  the image. `sessiond` requires `passkey` only, and without `passkey-fido2` a
  key's request answers `fail no-key`. It is not tied to one architecture: the
  default configurations of x86_64, the Raspberry Pi 4 and 5 and the VisionFive 2
  name it.
- `su` and SSH take no PIN and no security key of an account now. The console
  login and `passwd` take the PIN or the recovery code of an account without a
  password only, and no security key. `sudo` takes the PIN or a security key
  only with `--passkey`, except for an account without a password.
- `sudo --passkey` over SSH asks the PIN and the keys of the machine it runs on,
  not a key at the side of the person who logged in.
- SSH with a key held on a security key, and unlocking an encrypted home with a
  key (PRF), do not exist now.
- The application dialog does not use NFC readers. It is not offered on the login
  screen, in a headless session (a Remote Desktop one) or with the desktop's
  plain look.
- A key's PIN change and reset are not offered by Settings on Linux and FreeBSD.
- An account has at most five keys. The question whose key is present, and the
  removal of records at a reset, look at no more than 32 registered keys across
  all accounts.
- A registration is for this machine: it is in this machine's `/etc/passkey`.
- No screen can set up a Secure PIN yet; `passkey` takes `enroll-tpm` for it.
