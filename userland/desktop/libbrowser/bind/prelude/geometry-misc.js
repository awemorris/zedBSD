// zedBSD
// Copyright (C) 2026 Awe Morris
// SPDX-License-Identifier: Zlib

  // queueMicrotask is the global object's own property (a library that decides how to queue a microtask reads it there).
  if (typeof g.queueMicrotask === 'function' && !Object.prototype.hasOwnProperty.call(g, 'queueMicrotask')) def(g, 'queueMicrotask', g.queueMicrotask);
