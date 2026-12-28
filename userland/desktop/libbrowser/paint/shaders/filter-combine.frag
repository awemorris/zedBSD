// zedBSD browser: a <filter> program's pass of two pictures put together (feComposite, feBlend, feMerge) (filter.glsl).
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450
#extension GL_GOOGLE_include_directive : require

#define FILTER_PART FILTER_COMBINE
#include "filter.glsl"
