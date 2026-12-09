// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#ifndef DGL_PUGL_DISPLAY_INFO_HPP_INCLUDED
#define DGL_PUGL_DISPLAY_INFO_HPP_INCLUDED

#include "../Base.hpp"

#include <stdint.h>

START_NAMESPACE_DGL

// Native enumeration also serves Pugl-only code, which does not link DGL's geometry classes.
struct PuglDisplayInfo {
    struct Rectangle {
        int x, y, width, height;

        bool operator==(const Rectangle& other) const noexcept
        {
            return x == other.x && y == other.y && width == other.width && height == other.height;
        }
    };

    uintptr_t id = 0;
    Rectangle bounds = {};
    Rectangle workArea = {};
    double scaleFactor = 1.0;
    bool isPrimary = false;
    bool hasPosition = true;

    bool operator==(const PuglDisplayInfo& other) const noexcept
    {
        return id == other.id && bounds == other.bounds && workArea == other.workArea
            && scaleFactor == other.scaleFactor && isPrimary == other.isPrimary
            && hasPosition == other.hasPosition;
    }
};

END_NAMESPACE_DGL

#endif // DGL_PUGL_DISPLAY_INFO_HPP_INCLUDED
