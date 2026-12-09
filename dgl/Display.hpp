// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#ifndef DGL_DISPLAY_HPP_INCLUDED
#define DGL_DISPLAY_HPP_INCLUDED

#include "Geometry.hpp"

START_NAMESPACE_DGL

/** A display on the application's windowing system. */
struct DisplayInfo {
    /** Desktop bounds in the coordinate space of top-level window positions.
        On Wayland only the mode size in pixels is available. */
    Rectangle<int> bounds;

    /** The usable desktop rectangle, excluding panels and taskbars.
        An empty rectangle means the windowing system did not provide a work area. */
    Rectangle<int> workArea;

    /** The display's native UI scale. */
    double scaleFactor = 1.0;

    /** True for the primary display or the backend's default for initial placement. */
    bool isPrimary = false;

    /** False on Wayland, where the compositor keeps desktop placement private. */
    bool hasPosition = true;
};

END_NAMESPACE_DGL

#endif // DGL_DISPLAY_HPP_INCLUDED
