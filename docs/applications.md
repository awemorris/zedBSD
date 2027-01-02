Applications of the Keiland desktop
===================================

Status: user guide

Keiland is the desktop of zedBSD. Its x86_64 image comes with twenty
applications of its own, which are on App Home, the launcher of the desktop.
The images for the Raspberry Pi and the Vision Five 2 have the same
applications except the Installer. This page says what each application does.
Each one also has a manual page, such as `man files`.

## Web and communication

### Browser

A web browser on the project's own engine, `libbrowser`, which runs HTML, CSS
and JavaScript.

- Tabs, up to 32 in a window; a closed tab opens again with Ctrl+Shift+T.
- Find words in a page with Ctrl+F.
- A history of the pages visited.
- Bookmarks in folders, a bookmarks bar, and import and export of the HTML
  bookmark files of other browsers.
- Downloads saved in `~/Downloads`.
- PDF documents shown in the window, with text selection and links.
- Zoom from 50 to 300 percent.
- Video and sound in pages.
- Sign-in to web sites with a FIDO2 security key.

Start: `browser [URL]`

Opens: HTML pages, PDF documents, and PNG, JPEG, GIF, WebP and SVG images.

Limits: the engine is under development, and some web sites do not display or
work correctly. The PDF view does not search or print.

### Mail

A mail client for IMAP and SMTP accounts.

- Folders, the list of messages and the open message side by side.
- Search of the list by sender, subject and words.
- Write, reply, reply all, forward, archive and delete.
- Attach files from a file window or by dropping them on the window.
- Waits for new mail and shows a notification when it comes.
- Shows the fingerprint of a server certificate that cannot be verified, and
  trusts it only when you say so.
- Keeps passwords in the secret store of your account.

Start: `mailer`

Limits: a file received with a message is listed by name and size, and cannot
be opened or saved yet. Messages are read from the server each time the
program starts.

### Calendar

A calendar of events and memos.

- Month, week and day views.
- Events that repeat by day, week, month or year.
- Alerts of events, shown as notifications.
- Memos kept on a day.
- Calendars of your own, each a folder with a color.
- Text dragged from another window onto a day becomes an event.
- The iCloud calendars of an Apple account signed in to Settings.

Start: `calendar`

Files: events and memos are iCalendar (`.ics`) files under
`~/Documents/Calendar`.

Limits: iCloud calendars can be read but not changed.

### Phone

Calls, messages and contacts of a Bluetooth phone. To connect one, open
Settings, Bluetooth, and press **Use as phone** on your phone.

- The phone's contacts, and a timeline of calls and messages for each.
- Send and receive SMS.
- Send photos and videos as an MMS.
- Dial, answer and hang up calls on the phone.
- A notification when a message comes.
- Add, change and delete contacts, and search them by name or number.

Start: `phone`

Files: contacts are vCard files under `~/Documents/Phone`.

Limits: the computer needs a Bluetooth adapter. The sound of a call stays on
the phone.

## Files and documents

### Files

The file manager of the desktop.

- A first page with your folders and the files opened last.
- Icon and list views, tabs and several windows.
- Search by name, by kind (`kind:image`) or by extension (`.png`).
- A large view of a file with Space.
- Trash, and Undo of file operations.
- Opening a `.zip`, `.tar`, `.tar.gz` or `.tgz` archive extracts it.
- Mount and eject removable drives.
- The servers of Remote Files in the sidebar.
- The files of `~/Desktop` (or the folder `XDG_DESKTOP_DIR` names) on the desktop.

Start: `files [folder or file]`

### Text Editor

A plain text editor.

- Open, save, save as, and a list of recent files.
- Undo and redo.
- Find and replace.
- Line numbers, word wrap and text size.
- On a touch screen, a long press selects a word and handles move the ends of
  the selection.

Start: `textedit [file]`

Opens and saves: UTF-8, UTF-16 with a byte order mark, ISO-2022-JP, EUC-JP and
Shift_JIS. A file is saved in the encoding it was opened in when that encoding
holds all its characters.

### Notes

A handwritten notebook, and annotation of PDF files.

- Pen, marker, brush, pencil, watercolor, fill and eraser.
- Writing with a mouse, or with a pen tablet.
- Move, copy and delete strokes; move and resize the images and graphics of
  a PDF.
- Add text, change lines of text of a PDF, and insert images.
- Saves by itself, and recovers the notebook after a crash.
- Draws on the PDF of another program and saves the strokes into it.

Start: `notes [file.pdf]`

Files: notebooks are PDF files; new ones go to `~/Documents/Notes`.

Limits: Notes does not write on encrypted or signed PDF files.

### PDF Viewer

A viewer for PDF documents.

- One continuous column or one page at a time.
- Page thumbnails and the document's table of contents.
- Find text, and select and copy it.
- Zoom, fit to width or page, and rotate.
- Password-protected documents.
- Print on the default printer.
- Open the document in Notes to annotate it.

Start: `pdfviewer [file]`

Opens: PDF.

### Image Viewer

A viewer for the pictures of a folder.

- Go through the images of a folder, or show them as a slideshow.
- Zoom, rotate and full screen.
- Animated GIF images.
- Copy the picture to the clipboard.
- Set a PNG or JPEG picture as the wallpaper.
- Move a picture to the Trash, and take it back with Undo.

Start: `imageview [file or folder]`

Opens: PNG, JPEG and GIF.

## Photos, music and video

### Photos

A library of photos, kept in `~/Pictures/Media`.

- A grid of thumbnails in order of time.
- Import files or folders, or drag them from Files.
- Albums and favorites.
- Rotate, zoom and delete photos.
- A slideshow.

Start: `photos`

Imports: JPEG, PNG and GIF pictures, and MP4, MOV, M4V, 3GP, WebM, MKV and AVI
videos.

Limits: a picture is shown at no more than 2048 pixels on its longer side.

### Music

A player for the songs under `~/Music`.

- Albums, songs and cover pictures read from the files' tags.
- Search of the songs.
- Shuffle, and repeat of one song or of the list.
- Songs dragged from Files are added without copying them.
- A song file opened from Files plays at once.

Start: `music [file]`

Plays: M4A and MP4 (AAC), MP3, WAV and FLAC.

### Video Player

A player for video files.

- Play, pause, stop and seek.
- Skip 10 seconds back or forward.
- Full screen.
- A file dropped on the window opens.
- H.264 video is decoded by the GPU where it can be, and otherwise by the
  processor.

Start: `videoplayer [file]`

Plays: MP4, MOV, MKV, WebM, AVI, MPEG-TS and Ogg files, with H.264 video, and
H.265 or VP9 video on a GPU that decodes them; AAC, MP3, Opus, FLAC and PCM
sound.

Limits: other codecs need FFmpeg's `libavcodec`, which is not in the image.

## Other computers

### Remote Desktop

A client of the Remote Desktop Protocol, to work on the desktop of another
computer.

- A list of saved connections; up to eight connection windows at once.
- Sign-in with Network Level Authentication, and a check of the server's
  certificate.
- Text copied on one computer can be pasted on the other.
- Sound of the other computer plays on this one.
- Full screen, with keys that send the Windows key, Alt+Tab and Ctrl+Alt+Del
  to the other computer.

Start: `rdp` for the saved connections, or `rdp [user@]host[:port]`

Limits: Kerberos, file sharing and more than one monitor are not supported.
The server must send its screen through the RDP graphics pipeline.

### Remote Files

Shows folders of SFTP and SMB servers as folders in `~/Servers`, where every
program can read them.

- Add a server in the window, or with `remotefiles add`.
- Choose from the shared folders an SMB server lists.
- Connects your servers again when you sign in to the desktop, unless you turn
  that off for a server.
- Keeps passwords in the secret store of your account, if you like.
- Uses your SSH configuration and known hosts for SFTP.
- The connected servers also appear in the sidebar of Files.

Start: `remotefiles`

Limits: the folders are read-only. SFTP supports only `ssh-ed25519` keys.

### DisplaySync TV

Makes the screen of this computer a display for another computer on the same
network.

- The other computer finds it on the network and connects with an encrypted
  offer.
- From another zedBSD computer: Settings, Display, Network Displays.
- From Windows: with `mikuterm`.
- A window or full screen, with a name of your choice.

Start: `dispsink [--fullscreen] [--name=NAME]`

## Tools and system

### Terminal

A terminal emulator.

- Tabs and several windows.
- Find in the scrollback.
- Dark, light and high contrast themes, and text size.
- Edit the SSH configuration, make keys and look at known hosts.
- Open an SFTP session from the menu.
- Type with an input method, or turn it off for the window.

Start: `terminal`, or `terminal --command=COMMAND`

### Calculator

A calculator that works out a whole expression when you press `=`.

- Multiplication and division before addition and subtraction, and
  parentheses.
- Percentages.
- Basic and scientific keys, with angles in degrees or radians.
- A history of up to 200 calculations.
- Copy and paste of expressions and answers.

Start: `calculator`

### System Monitor

Shows the processor, GPU, memory, network and disks of the computer.

- The state of the system graded at the center.
- A card for each part, with a graph over a time range.
- The processes that use the processor most.
- End a process of your own from that list.

Start: `monitor`

Limits: a value the system does not report is shown as 0.

### Settings

The settings of the desktop and the computer.

- Wi-Fi, Ethernet, Bluetooth and network settings.
- Dark, light and glass appearance, and the wallpaper.
- Sound, displays, languages and input methods.
- Keyboard, mouse, touchpad, printers, storage and power.
- Remote Login (SSH) and Remote Desktop access to this computer.
- Users, passwords, PINs and security keys.
- Date and time zone, system updates, and licenses.

Start: `settings`, or `settings PAGE` such as `settings display`

### Installer

Installs zedBSD on a disk of an x86_64 PC.

- Choose a published release of the system and download it.
- Use a whole disk, or free space on a disk with a GPT partition table.
- Install default packages such as Chromium, or leave them out.
- Asks for administrator permission before it starts.

Start: Installer on App Home.

Limits: the PC must be started with UEFI and connected to a network. The
installer makes a swap partition of 16 GiB.

## Built into the desktop

These belong to the desktop itself rather than to an application.

- **App Home** lists the applications, with a search. Open it with the Super
  (Windows) key, or by swiping from the top-left corner or the bottom edge.
- **Windows** float, or fill the screen with their title bar in the system bar.
  They can take half of the screen, and an overview shows all of them
  (Super+Tab, or a swipe from the top edge). Alt+Tab switches applications.
- **Three desktops**, changed with Ctrl+Alt+Left and Ctrl+Alt+Right.
- **Fullscreen video and games** that ask for it are shown straight on the
  display, without being composed with other windows.
- **On-screen keyboard**: swipe from the bottom-left corner for a QWERTY
  keyboard, or from the bottom-right corner for a flick keyboard. It also
  takes handwriting.
- **Input methods**: Japanese (romaji to kana and kanji), SKK, and Chinese
  (Pinyin).
- **Notes in a swipe**: from the top-right corner.
- **Screenshots** with Shift+Super+S, saved in `~/Pictures`.
- **Screen recording** with Shift+Super+R, of the screen, a window or an area,
  with the system's sound and the microphone if you choose. Saved as MP4 in
  `~/Videos`.
- **Status panel**: Wi-Fi, Bluetooth, volume, input language and battery.
- **Notifications** from applications.
- **Sign-in and lock screen** with a password, a PIN or a security key.
- **Several displays**, including network displays.
- **Printing** to IPP and LPD printers, set up in Settings.

## More applications

Other software comes from the ports tree and installs with `sysinst`. For
x86_64 the published packages include Chromium, Emacs (terminal only),
development tools such as clang and cmake, and common libraries; see
[Ports](../README.md#ports).

Programs that use the standard Wayland protocol run on the desktop, and X11
programs run through the X server that comes with it.
