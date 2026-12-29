# Keiland artwork

`zedbsd-boot-splash.png` is the boot screen: the mark, the word
"zedBSD", "operating system", a dotted spinner, over a bright blurred
lake landscape. `zedbsd-boot-splash-vertical.png` is the same for a
screen held upright.

Fonts do not reach a picture made with them. It is the design base for
the boot screen, the wallpaper, the greeter, the lock screen and the
file manager's Welcome. Other reference pictures stay out of the tree.

## The mark

The mark (mark.c) is two panes of frosted glass in blue: a tall bar with
rounded corners, and a leaf that leans from the bar's foot to the upper
right, over it. Where the two overlap the glass is deeper. A soft light
runs inside every edge and a sheen falls over the upper part.

It takes its motif from the sacred stone rod and stone boat of the Jomon
period at the Togariishi site, held as the gods of the descendants'
prosperity.

mark.c draws the mark as layers of coverage at any size; mark.h gives
the colours of each layer (kl_mark_colour), one set for pictures and
pages and a deeper one for the system bar. Every program that shows
the mark draws it from these, so it is the same everywhere.
