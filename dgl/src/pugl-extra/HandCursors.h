// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#ifndef DGL_HAND_CURSORS_H_INCLUDED
#define DGL_HAND_CURSORS_H_INCLUDED

enum { PUGL_HAND_CURSOR_SIZE = 16, PUGL_HAND_CURSOR_HOTSPOT = 8 };

// Cursor fallback bitmaps. X is black, a dot is white, and the rest is transparent.
static const char puglHandCursorPixels[2][PUGL_HAND_CURSOR_SIZE][PUGL_HAND_CURSOR_SIZE + 1] = {
  {
    "       XX",
    "    XX X.X XX",
    "   X.XXX.XX.XXX",
    "   X..XX.XX.X.X",
    "   X..X..X..X.X",
    "XX X........X.X",
    "X.XX..........X",
    "X..X..........X",
    " X............X",
    " X............X",
    "  X..........X",
    "   X.........X",
    "    X.......X",
    "    X.......X",
    "    X.......X",
    "    XXXXXXXXX",
  },
  {
    "     XX XX XX",
    "    X.XX.XX.XX",
    "  XX...X..X..XX",
    " X.X..........X",
    " X.X..........X",
    " X..X.........X",
    " X...X........X",
    " X.........XXX",
    " X.........X",
    "  X........X",
    "   X......X",
    "   X......X",
    "   X......X",
    "   XXXXXXXX",
    "",
    "",
  },
};

#endif // DGL_HAND_CURSORS_H_INCLUDED
