The licenses of mikuterm and what it brings
===========================================

mikuterm.exe is Awe Morris's own work under the zlib license
(zedBSD-LICENSE.txt): the terminal, libkeiland, libtruetype, the PNG and
zlib readers, the SSH client and libcrypto.  Copyright (C) 2026
Awe Morris.  mikuterm's icon is Awe Morris's too, under the same license.

In the arm64 builds made with clang, the H.264 decoder's NEON code includes
LLVM's <arm_neon.h>, under that header's permission notice
(arm_neon-LICENSE.txt).

The terminal's table of East Asian widths is derived from the Unicode
Character Database (Unicode-License-V3.txt).

The building and the reading of the Huffman tables in the zlib reader follow
puff.c of zlib 1.3.1, Copyright (C) 2002-2013 Mark Adler, under the same
zlib license.

The derivation of the key of an encrypted private key file follows
OpenBSD's bcrypt_pbkdf, Copyright (c) 2013 Ted Unangst
(bcrypt_pbkdf-LICENSE.txt).

The carry-less product in libcrypto's AES-GCM follows BearSSL 0.6,
Copyright (c) 2016 Thomas Pornin, under the MIT License
(BearSSL-LICENSE.txt).

The bold outlines of libtruetype follow FreeType 2.13.3, under the FreeType
Project License (FreeType-FTL.txt, FreeType-NOTICE.txt).

The fonts in share/fonts:

  keiland.ttf, keiland-bold.ttf, keiland-mono.ttf
      Mahora (Mahora-LICENSE.txt)
  keiland-fallback-mono.ttf
      JetBrains Mono (JetBrainsMono-OFL.txt, SIL Open Font License 1.1)
  keiland-fallback.ttf
      Droid Sans Fallback (DroidSansFallback-LICENSE.txt, Apache License 2.0)
  keiland-hebrew.ttf, keiland-thai.ttf, keiland-math.ttf,
  keiland-symbols2.ttf, keiland-symbols.ttf, keiland-latin.ttf,
  keiland-yi.ttf, keiland-kannada.ttf, keiland-canadian.ttf
  and keiland-tibetan.ttf
      Noto Sans Hebrew, Thai, Math, Symbols 2, Symbols, Noto Sans, Yi,
      Kannada, Canadian Aboriginal and Noto Serif Tibetan, Copyright 2022
      The Noto Project Authors (their NotoSans*-OFL.txt and
      NotoSerifTibetan-OFL.txt, SIL Open Font License 1.1)
  keiland-hangul.ttf
      Gothic A1, (C) Copyright HanYang I&C Co.,Ltd. (GothicA1-OFL.txt,
      SIL Open Font License 1.1)
  keiland-emoji.ttf
      Noto Color Emoji 2.047, Copyright 2022 Google Inc.
      (NotoColorEmoji-OFL-1.1.txt, SIL Open Font License 1.1)
  unifont.ttf
      GNU Unifont 15.0.06 (unifont_jp-15.0.06.ttf), Copyright (C)
      1998-2023 Roman Czyborra, Paul Hardy, Qianqian Fang, et al.
      (Unifont-OFL-1.1.txt, SIL Open Font License 1.1; dual-licensed
      with GNU GPLv2+ with the GNU Font Embedding Exception)
