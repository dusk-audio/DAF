// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#pragma once

#include "Base.hpp"
#include "DearImGui/imgui.h"

START_NAMESPACE_DGL

inline MouseCursor mapImGuiMouseCursor(const ImGuiMouseCursor cursor) noexcept
{
    switch (cursor)
    {
    case ImGuiMouseCursor_None:       return kMouseCursorNone;
    case ImGuiMouseCursor_TextInput:  return kMouseCursorCaret;
    case ImGuiMouseCursor_ResizeAll:  return kMouseCursorAllScroll;
    case ImGuiMouseCursor_ResizeNS:   return kMouseCursorUpDown;
    case ImGuiMouseCursor_ResizeEW:   return kMouseCursorLeftRight;
    case ImGuiMouseCursor_ResizeNESW: return kMouseCursorUpRightDownLeft;
    case ImGuiMouseCursor_ResizeNWSE: return kMouseCursorUpLeftDownRight;
    case ImGuiMouseCursor_Hand:       return kMouseCursorHand;
    case ImGuiMouseCursor_NotAllowed: return kMouseCursorNotAllowed;
    case ImGuiMouseCursor_Grab:       return kMouseCursorGrab;
    case ImGuiMouseCursor_Grabbing:   return kMouseCursorGrabbing;
    default:                         return kMouseCursorArrow;
    }
}

class ImGuiNativeCursor
{
public:
    template <class SetCursor>
    void update(const ImGuiMouseCursor requested, const ImGuiIO& io, const SetCursor& setCursor)
    {
        if (io.ConfigFlags & ImGuiConfigFlags_NoMouseCursorChange)
        {
            lastCursor = -1;
            return;
        }

        const MouseCursor cursor = io.MouseDrawCursor ? kMouseCursorNone : mapImGuiMouseCursor(requested);
        if (lastCursor != cursor)
        {
            lastCursor = cursor;
            setCursor(cursor);
        }
    }

private:
    int lastCursor = -1;
};

END_NAMESPACE_DGL
