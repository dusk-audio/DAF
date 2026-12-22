// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#ifndef DGL_WINDOW_ICON_HPP_INCLUDED
#define DGL_WINDOW_ICON_HPP_INCLUDED

#include "Base.hpp"

START_NAMESPACE_DGL

/**
   One size of an icon, see Window::setIcon().

   The pixels are 4 bytes each: red, green, blue and alpha. They start with the top row, the rows
   follow each other without a gap, and the colours are not multiplied by alpha.
*/
struct WindowIcon {
    uint width;
    uint height;
    const uchar* pixels;
};

END_NAMESPACE_DGL

#endif
