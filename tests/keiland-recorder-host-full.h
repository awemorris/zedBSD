/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Given to the host build of the recorder's output.c with -include, so that it
 * asks a disk that is nearly full (tests/keiland-recorder-host-stub.c) instead
 * of the host's.
 */

#include <sys/statvfs.h>

int record_test_fstatvfs(int descriptor, struct statvfs *disk);

#define fstatvfs record_test_fstatvfs
