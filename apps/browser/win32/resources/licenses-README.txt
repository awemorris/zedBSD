Mikuscape for Windows: the licences of what it is made of
================================================================

Mikuscape.exe is one program into which every library below is linked.
This directory holds the licence of each part, as its authors give it.

zedBSD-LICENSE.txt
    Mikuscape and the libraries of the zedBSD tree it is built from
    (the browser's engine, its media, its text and pictures, the Keiland
    toolkit, and its TLS for https, libssl and libcrypto):
    the zlib licence.  Copyright (C) 2026 Awe Morris.
    The building and the reading of the prefix codes in the zlib and Brotli
    decoders follow puff.c of zlib 1.3.1, Copyright (C) 2002-2013 Mark
    Adler, under the same licence.

Mahora-LICENSE.txt
    The Mahora fonts (share/fonts/keiland.ttf, keiland-bold.ttf,
    keiland-mono.ttf): the zlib licence.

JetBrainsMono-OFL.txt
    JetBrains Mono (share/fonts/keiland-fallback-mono.ttf): the SIL Open
    Font License 1.1.

DroidSansFallback-LICENSE.txt
    Droid Sans Fallback (share/fonts/keiland-fallback.ttf): the Apache
    License 2.0, with Google's copyright notice and the licence's full
    text.

VL-Gothic-LICENSE.txt
    VL Gothic (share/fonts/keiland-fallback-ja.ttf): the M+ FONTS
    licence, the Sazanami font licence and the BSD 3-Clause License,
    with its authors' copyright notices.

NotoColorEmoji-OFL.txt
    Noto Color Emoji (share/fonts/keiland-emoji.ttf): the SIL Open Font
    License 1.1.

NotoSansHebrew-OFL.txt, NotoSansThai-OFL.txt, GothicA1-OFL.txt,
NotoSansSymbols2-OFL.txt, NotoSansSymbols-OFL.txt, NotoSansMath-OFL.txt,
NotoSans-OFL.txt, NotoSansYi-OFL.txt, NotoSansKannada-OFL.txt,
NotoSansCanadianAboriginal-OFL.txt, NotoSerifTibetan-OFL.txt
    The fonts of other scripts and of signs (share/fonts/keiland-hebrew.ttf,
    keiland-thai.ttf, keiland-hangul.ttf, keiland-symbols2.ttf,
    keiland-symbols.ttf, keiland-math.ttf, keiland-latin.ttf,
    keiland-yi.ttf, keiland-kannada.ttf, keiland-canadian.ttf and
    keiland-tibetan.ttf): Noto Sans Hebrew, Thai, Symbols 2, Symbols, Math,
    Noto Sans, Yi, Kannada, Canadian Aboriginal and Noto Serif Tibetan of
    the Noto Project Authors, and Gothic A1 of HanYang I&C: the SIL Open
    Font License 1.1.

WHATWG-entities.txt
    The table of HTML's named character references in the browser's
    engine, from the WHATWG HTML Living Standard.

WHATWG-encoding.txt
    The labels and indexes of the text encodings in the browser's engine,
    from the WHATWG Encoding Standard.

Unicode-License-V3.txt
    The Unicode data in the browser's engine (the case mappings, and the
    time zones' names from CLDR): the Unicode License v3.

ca-certificates-MPL-2.0.txt
    The trusted roots in share/certs/ca-certificates.pem, Mozilla's: the
    Mozilla Public License 2.0.

Public-Suffix-List-MPL-2.0.txt
    The Public Suffix List in the browser's engine, used to check the
    sites a security key may sign for: the Mozilla Public License 2.0.

RFC7932-BSD-2-Clause.txt
    The Brotli decoder's static dictionary, word transformations and
    context tables (libbrotli), taken from RFC 7932, and its change of
    letters to upper case and undoing of the move-to-front transform,
    adapted from the code in that RFC: the BSD 2-Clause License of the
    IETF Trust.

brotli-MIT.txt
    Parts of libbrotli's reading of prefix codes follow the Brotli library
    1.1.0 (Copyright (c) 2009, 2010, 2013-2016 by the Brotli Authors): the
    MIT License.

BearSSL-LICENSE.txt
    The carry-less product in libcrypto's AES-GCM follows BearSSL 0.6
    (Copyright (c) 2016 Thomas Pornin): the MIT License.

arm_neon-LICENSE.txt (in the ARM64 builds made with clang)
    The NEON intrinsics of LLVM's <arm_neon.h>, compiled into the H.264
    decoder (libmedia of this project): the permission notice of that
    header.

libjpeg-README.ijg.txt, libjpeg-LICENSE.md.txt
    This software is based in part on the work of the Independent JPEG Group.
    The JPEG decoder (libjpeg of this project) takes parts from
    libjpeg-turbo 3.1.0, which comes from that group's software: the
    Independent JPEG Group's license, and the description of
    libjpeg-turbo's licenses.

libwebp-COPYING.txt, libwebp-PATENTS.txt
    The WebP decoder (libwebp of this project) takes values and decoding
    steps from Google's libwebp 1.5.0: the BSD 3-Clause License, and the
    patent grant that goes with that library.

FreeType-FTL.txt, FreeType-NOTICE.txt
    The bold outlines of the text reader (libtruetype of this project)
    follow FreeType 2.13.3: the FreeType Project License, and the notice it
    asks for.
