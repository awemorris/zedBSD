# Security keys and smart card readers

Status: specification

Which program uses these devices for what, and which of them a new program
uses, is in [Security keys and account sign-in](../architecture/passkey.md).

zedBSD gives programs two device interfaces for FIDO security keys and smart
cards. Both are used through `open`, `read`, `write`, `poll` and `ioctl`. The
code that speaks CTAP on top of them, `libpasskey`
([`userland/base/libpasskey`](../../userland/base/libpasskey)), is a set of
sources that `passkey-fido2`, `fidoctl` and the compositor compile in.

| Node | Header | Carries |
| --- | --- | --- |
| `/dev/input/hidrawN` | [`<uapi/hidraw.h>`](../../include/uapi/hidraw.h) | Raw reports of a HID interface that is not an input device: first the FIDO authenticators (CTAPHID over USB). Source: [`hidraw.c`](../../src/drivers/generic/hidraw.c). |
| `/dev/smartcardN` | [`<uapi/ccid.h>`](../../include/uapi/ccid.h) | ISO 7816 APDUs to the card in one slot of a USB CCID reader: a contactless card on an NFC reader (ISO 14443-4), or a security key's own CCID interface. Source: [`smartcard.c`](../../src/drivers/generic/smartcard.c), [`usb-ccid.c`](../../src/drivers/usb/usb-ccid.c). |

A node number is an allocation result, not an identity; programs enumerate the
nodes, ask what each is, and choose by that.

## Permissions

Both kinds of node are created owned by root, mode 0600. While a graphical
session runs, `sessiond` gives every `hidraw` and `smartcard` node to the
session's user (mode 0600) and returns them to root when it stops. The login
screen is never given them: a security-key login is done by `/usr/sbin/passkey`,
which opens the nodes as root. Whoever can open a key's node can ask the key to
sign; the key's own user presence (touch) and user verification (PIN) are what
protect the user. Taking a node away does not revoke a descriptor that is
already open. An application does not open a key itself to sign in to a web
site: it asks the compositor, which opens the nodes
([Keiland](../architecture/keiland.md#1-on-zedbsd)), as `fidoctl`
([`userland/base/fidoctl`](../../userland/base/fidoctl)) does for the key's own
settings.

Arrival and removal of a node are posted to `/dev/system`: as an input event
(`KERN_SYSTEM_EVENT_INPUT`) with subject `hidrawN`, and as a USB event
(`KERN_SYSTEM_EVENT_USB`) with subject `smartcardN`.

## Raw HID: `/dev/input/hidrawN`

A HID interface whose report descriptor's first top-level collection is the
FIDO Alliance's (usage page `0xF1D0`, usage `0x01`, CTAPHID) is published as a
raw node instead of an event device. Keyboards, pointers, touch screens and
pens stay [event devices](evdev.md). The other interfaces of a security key are
unchanged: its OTP keyboard interface stays a keyboard (the OTP function is not
used), and its CCID interface is a smart card reader. A test kernel can add a
loopback authenticator (`HIDRAW_BUS_VIRTUAL`).

`read` and `write` mean what they mean on Linux's hidraw, so the same bytes
work on both systems:

- `read` returns one input report; a device that numbers its reports puts the
  report ID in the first byte. A buffer shorter than the report receives its
  first bytes. An empty queue waits, or fails with `EAGAIN` on a non-blocking
  file.
- `write` sends one output report. The first byte is the report ID, `0` for a
  device that does not number its reports (that byte is then not sent). It
  returns the whole length once the device has taken the report. A length
  below 2 or above the output report size plus one fails with `EINVAL`. A USB
  device that does not take the report within 5 seconds fails with the
  transfer's error.
- `poll` reports `POLLIN` while a report waits, `POLLOUT` while the device is
  present, `POLLHUP` once it is gone. Then `read` and `write` fail with
  `ENODEV`.

Each open has its own queue of `HIDRAW_QUEUE` (64) input reports, so two
programs each see every report; a full queue drops its oldest report. The
largest report is `HIDRAW_REPORT_MAX` (1024) bytes without the ID. Output
reports from several opens go out one at a time in write order. A CTAPHID
program tells its own traffic apart by channel ID, or takes the device alone
with `HIDRAW_GRAB`.

| Request | Argument | Answer |
| --- | --- | --- |
| `HIDRAW_GET_INFO` | `struct hidraw_info` | Bus (`HIDRAW_BUS_USB` or `HIDRAW_BUS_VIRTUAL`), vendor, product, release, USB interface number, top collection's usage page and usage, largest input and output report (without the ID byte), and `HIDRAW_INFO_NUMBERED` when reports are numbered. |
| `HIDRAW_GET_DESCRIPTOR` | `struct hidraw_descriptor` | The report descriptor as the device gave it (at most `HIDRAW_DESCRIPTOR_MAX`, 4096 bytes). |
| `HIDRAW_GET_NAME` | `struct hidraw_text` | The product name, NUL-terminated (at most 63 bytes). |
| `HIDRAW_GET_PHYS` | `struct hidraw_text` | The device's place, such as `usb1/port2/device3/interface1`. |
| `HIDRAW_GRAB` | `int` | Nonzero takes the device for this open alone; 0 gives it back. While held, other opens receive no input report (reports they had not read are dropped) and their writes fail with `EBUSY`; a second grab fails with `EBUSY`. The holder's last close releases it. |

Any other request fails with `ENOTTY`. `libpasskey` accepts a node as a key when
`HIDRAW_GET_INFO` reports the FIDO usage page and the CTAPHID usage, and does
not use a key whose reports are numbered.

## Smart card slots: `/dev/smartcardN`

Every slot of a USB CCID reader (interface class `0x0B`) that exchanges whole
APDUs is a node of its own: an NFC reader's contactless slot, its SAM slot, a
security key's CCID interface. A reader that exchanges only TPDUs or characters
is not published. The reader frames the APDUs for the card; the kernel carries
whole APDUs and answers.

Any number of opens may read the status and watch for cards. Using the card is
exclusive: `CCID_POWER_ON` claims the slot for that open file, and until
`CCID_POWER_OFF` or the file's last close no other open may power the card or
send it APDUs (`EBUSY`). The last close of the claiming file powers the card
off, so no application's state (a verified PIN, a selected applet) passes to the
next program.

| Request | Argument | Answer |
| --- | --- | --- |
| `CCID_GET_INFO` | `struct ccid_info` | Reader vendor, product, release; interface number; this slot and the reader's slot count; the class descriptor's `dwFeatures`, `dwProtocols`, `dwMaxCCIDMessageLength`; the longest command and answer this slot takes; flags `CCID_INFO_EXTENDED_APDU` (the reader takes extended APDUs) and `CCID_INFO_CLAIMED` (this open holds the claim); the product name. |
| `CCID_GET_STATUS` | `struct ccid_status` | `CCID_CARD_ABSENT`, `PRESENT` or `POWERED`; the ATR while powered (at most `CCID_ATR_MAX`, 33 bytes); the change count, which grows at every insertion and removal. |
| `CCID_POWER_ON` | `struct ccid_status` | Claims the slot, powers the card, returns its ATR. `ENXIO` when no card is present, `EBUSY` when another open holds the slot. |
| `CCID_POWER_OFF` | none | Powers the card off and releases the claim. `EPERM` if the open does not hold it. |
| `CCID_TRANSMIT` | `struct ccid_transmit` | Sends one command APDU and returns the response APDU with its status word. `EPERM` without the claim; `ENXIO` when the card is gone. |

`struct ccid_transmit` uses 64-bit pointers and sizes, so 32-bit and 64-bit
programs pass the same structure: `command` and `command_size` (at most the
slot's longest command), `response` and `response_capacity`, `timeout_ms`, and
the returned `response_size`. A `timeout_ms` of 0 means
`CCID_TRANSMIT_DEFAULT_MS` (30 s); a larger value is clamped to
`CCID_TRANSMIT_MAX_MS` (120 s). The deadline holds even while the card asks for
more time. On a deadline (`ETIMEDOUT`) or a signal (`EINTR`) the kernel aborts
the command at the reader; the card stays powered but its state is unknown, so
a careful program powers it off and on again. An answer longer than
`response_capacity` fails with `EMSGSIZE` and is dropped. The longest APDU in
either direction is `CCID_APDU_MAX`.

Whether a card accepts extended-length APDUs is the card's matter. A program
that needs long messages sends short APDUs with ISO 7816-4 command chaining and
collects long answers with `GET RESPONSE` (`61xx`).

`read` returns whole `struct ccid_event` records, one per insertion
(`CCID_EVENT_INSERTED`) or removal (`CCID_EVENT_REMOVED`) after the open, with
the slot's change count. A buffer smaller than a record fails with `EINVAL`; an
empty queue waits, or fails with `EAGAIN` on a non-blocking file. Each open
keeps up to `CCID_EVENT_QUEUE` (16) records and drops the oldest. `poll`
reports `POLLIN` while a record waits and `POLLHUP` once the reader is gone;
then every call fails with `ENODEV`.
