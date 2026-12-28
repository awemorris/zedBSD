// zedBSD browser: a <filter> program's pass of one axis of a Gaussian blur (filter.glsl).
// Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#version 450
#extension GL_GOOGLE_include_directive : require

#define FILTER_PART FILTER_BLUR
#include "filter.glsl"
