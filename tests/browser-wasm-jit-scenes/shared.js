// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib
//
// The run of two instances on one memory (module.js) in a few short turns, so
// that the JavaScript import's garbage, its growth of the memory and its run
// of the loop from inside itself meet machine code just after it was made.

runShared([6, 15], 3);
