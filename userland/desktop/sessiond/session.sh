#!/bin/sh
# The graphical session sessiond starts after a login, as the user, with HOME, USER, LOGNAME, PATH, SHELL and
# XDG_RUNTIME_DIR (the user's own directory, /run/user/UID) set.  Installed as /etc/keiland/session.  The
# session lasts as long as the compositor does: App Home's Log Out ends it, and sessiond shows the greeter again.
# sessiond passes --control-fd=3 (its socket; the compositor says READY on it before it takes the display from the
# greeter) and --seat-fd=4 (the socket sessiond opens the input devices on for it), which go to the compositor with
# the other arguments.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

# The usual folders, which Files shows in its sidebar and on its Home page (like xdg-user-dirs).
for folder in Desktop Documents Downloads Pictures Music Movies; do
	mkdir -p "$HOME/$folder"
done

# The same folders for the programs that look them up by their XDG names (as xdg-user-dirs-update writes them):
# without the file the lookup answers HOME, so a browser would save its downloads there.  Written only when it is
# missing, so a file the user changed is kept.
config=${XDG_CONFIG_HOME:-$HOME/.config}
if [ ! -e "$config/user-dirs.dirs" ]; then
	mkdir -p "$config"
	cat > "$config/user-dirs.dirs" <<'EOF'
# The user's folders by their XDG names, written by the session when it found none.  Each value is
# "$HOME/<folder>" or an absolute path; edit it to move a folder (the session does not write it again).
XDG_DESKTOP_DIR="$HOME/Desktop"
XDG_DOCUMENTS_DIR="$HOME/Documents"
XDG_DOWNLOAD_DIR="$HOME/Downloads"
XDG_PICTURES_DIR="$HOME/Pictures"
XDG_MUSIC_DIR="$HOME/Music"
XDG_VIDEOS_DIR="$HOME/Movies"
EOF
fi

# The compositor, with the wallpaper when the image has one; its socket in the runtime directory.
picture=
[ -f /usr/share/keiland/wallpaper.png ] && picture=--wallpaper=/usr/share/keiland/wallpaper.png
exec /usr/bin/wayland --session --glass --socket="$XDG_RUNTIME_DIR/wayland-0" $picture "$@"
