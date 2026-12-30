#!/usr/bin/env python3
"""The pictures tests/wallpaper-decode-host-test reads, written into a folder.

Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
"""
import io
import struct
import sys

from PIL import Image

# The colours of the 4 by 2 picture, row by row: eight that cannot be taken for one another.
COLOURS = [(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0),
           (255, 0, 255), (0, 255, 255), (0, 0, 0), (255, 255, 255)]


def exif(orientation, order, kind=3, count=1, entries=1, directory=8):
	"""An EXIF block whose first directory holds the orientation, in a byte order (II or MM)."""
	e = "<" if order == b"II" else ">"
	value = struct.pack(e + "H", orientation) + b"\0\0"
	entry = struct.pack(e + "HHI", 0x0112, kind, count) + value
	tiff = order + struct.pack(e + "HI", 42, directory) + struct.pack(e + "H", entries) + entry + b"\0\0\0\0"
	return b"Exif\0\0" + tiff


def with_app1(jpeg, block):
	"""A JPEG with an APP1 marker of exactly these bytes after its start."""
	return jpeg[:2] + b"\xff\xe1" + struct.pack(">H", len(block) + 2) + block + jpeg[2:]


def jpeg_bytes(image, **options):
	"""A picture as a JPEG's bytes."""
	out = io.BytesIO()
	image.save(out, "JPEG", **options)
	return out.getvalue()


def put(folder, name, data):
	"""Writes a file."""
	with open(folder + "/" + name, "wb") as file:
		file.write(data)


def main():
	"""Writes every picture."""
	folder = sys.argv[1]
	small = Image.new("RGB", (4, 2))
	small.putdata(COLOURS)
	plain = jpeg_bytes(small, quality=100, subsampling=0)
	for orientation in range(1, 9):
		order = b"II" if orientation % 2 else b"MM"
		put(folder, "o%d.jpg" % orientation, with_app1(plain, exif(orientation, order)))

	# Blocks that lie: each must read as stored.
	whole = exif(6, b"II")
	lies = [
		whole[:12], whole[:13], whole[:14], whole[:15], whole[:17], whole[:18], whole[:20],
		exif(6, b"II", directory=1000), exif(6, b"II", directory=0xfffffff0),
		exif(6, b"II", entries=0), exif(6, b"MM", entries=0xffff)[:20] + b"\0" * 8,
		exif(6, b"II", kind=4), exif(6, b"II", count=2), exif(6, b"II", count=0), exif(9, b"II"),
		b"Exif\0\0XX*\0\x08\0\0\0", b"Exif\0\0II+\0\x08\0\0\0", whole[:len(whole) - 8],
	]
	for index, block in enumerate(lies):
		put(folder, "lie%d.jpg" % index, with_app1(plain, block))
	put(folder, "lies", str(len(lies)).encode())

	# Large ones: scaled down to within the limits.
	put(folder, "wide.jpg", jpeg_bytes(Image.new("RGB", (9000, 100), (10, 200, 30)), quality=90))
	large = jpeg_bytes(Image.new("RGB", (6000, 4000), (200, 30, 90)), quality=90)
	put(folder, "large.jpg", large)
	put(folder, "large6.jpg", with_app1(large, exif(6, b"MM")))

	# A header naming a picture no scale brings within the limits.
	at = plain.index(b"\xff\xc0")
	put(folder, "huge.jpg", plain[:at + 5] + struct.pack(">HH", 65500, 65500) + plain[at + 9:])

	# Ordinary ones: decoded as libjpeg and libpng decode them.
	gradient = Image.new("RGB", (640, 480))
	gradient.putdata([(x % 256, y % 256, (x * y) % 256) for y in range(480) for x in range(640)])
	normal = jpeg_bytes(gradient, quality=85)
	put(folder, "normal.jpg", normal)
	put(folder, "normal1.jpg", with_app1(normal, exif(1, b"II")))
	clear = Image.new("RGBA", (31, 17), (40, 80, 120, 128))
	out = io.BytesIO()
	clear.save(out, "PNG")
	put(folder, "normal.png", out.getvalue())
	wide = io.BytesIO()
	Image.new("RGB", (9000, 1), (1, 2, 3)).save(wide, "PNG")
	put(folder, "wide.png", wide.getvalue())

	# Cut off in the middle.
	put(folder, "cut.jpg", normal[:len(normal) // 2])
	put(folder, "cuthead.jpg", normal[:40])


if __name__ == "__main__":
	main()
