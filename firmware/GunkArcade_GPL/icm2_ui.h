/*
 * GunkArcade_GPL (app1 @ 0x650000) — Standalone GPL-2.0 Arcade Partition
 * Copyright (c) 2026 John Benjamin Sanderson / Sanderson Tech LLC.
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Note: The separate firmware/GunkDiag/ (app0) diagnostic target is licensed
 * separately under root LICENSE.md; this author-owned source file inside
 * firmware/GunkArcade_GPL/ (app1) is licensed under GPL-2.0-or-later.
 */
#pragma once
#include <LovyanGFX.hpp>
#include "ui_theme.h"
const lgfx::IFont* icm2UiFont24();
const lgfx::IFont* icm2UiFont30();
const UiThemePalette& icm2UiActivePalette();
void icm2UiMarkAllDirty();
