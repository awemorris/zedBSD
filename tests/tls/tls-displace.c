/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A word that tls-displace.ld places right before .tdata, so that the
 * TLS segment starts off its alignment: a placement lld only gives
 * when something precedes the segment in its load segment.
 */

/* The word, kept although nothing reads it. */
__attribute__((section(".tls_displace"), used)) int tls_displace_word = 1;
