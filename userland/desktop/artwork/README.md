# Keiland artwork

`zedbsd-boot-splash.png` is the boot screen: the mark, the word
"zedBSD", "operating system", a dotted spinner, over a bright blurred
lake landscape. `zedbsd-boot-splash-vertical.png` is the same for a
screen held upright.

Fonts do not reach a picture made with them. It is the design base for
the boot screen, the wallpaper, the greeter, the lock screen and the
file manager's Welcome. Other reference pictures stay out of the tree.

## The mark

The mark (mark.c) is a Baikamo flower (Ranunculus nipponicus var.
submersus), the water crowfoot whose small white flowers open in clear,
cold spring streams. It is drawn as frosted glass in the desktop's
colours: five white petals with notched tips, a sky blue shade towards
the heart and along the outline, a soft light inside the edge and a
sheen over the top, a warm yellow heart, and pale blue veins in the
gaps between the petals (left out of a small mark). The petals turn a
little, as the flower does in the current.

mark.c draws the mark as layers of coverage at any size; mark.h gives
the colours of each layer (kl_mark_colour), one set for pictures and
pages and a deeper one for the system bar. Every program that shows
the mark draws it from these, so it is the same everywhere.

## How the splash was made

The splash pictures had an earlier mark in the same place. It was taken
out and the new one put in by a script:

1. The background under the old mark was estimated by filling a box
   round it from the box's edge, every pixel the mean of its
   neighbours; the old mark is where the picture differs from that,
   widened a little to take its soft edge.
2. Only those pixels were filled again the same way from the landscape
   round them, with a faint grain like the picture's. The word, the
   line under it and the spinner's place lie outside the box and are
   untouched.
3. The mark was rendered by mark.c (the colours for pictures), 264
   pixels a side on the landscape picture and 272 on the upright one,
   over a soft white glow of its own shape, centred across the picture
   with the word and the spinner, at the height of the old mark.
