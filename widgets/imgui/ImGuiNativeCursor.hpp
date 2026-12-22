// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#pragma once

#include "SubWidget.hpp"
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
        apply(cursor, setCursor);
    }

    template <class SetCursor>
    void release(const SetCursor& setCursor)
    {
        if (lastCursor != -1)
            apply(kMouseCursorArrow, setCursor);
    }

private:
    template <class SetCursor>
    void apply(const MouseCursor cursor, const SetCursor& setCursor)
    {
        if (lastCursor != cursor)
        {
            lastCursor = cursor;
            setCursor(cursor);
        }
    }

    int lastCursor = -1;
};

// DGL offers an event to siblings front-to-back and to a widget's children
// before the widget itself. The first hovered bridge gets the window cursor.
class ImGuiWindowCursor
{
public:
    void addWidget() noexcept { ++widgets; }

    bool removeWidget(const Widget* const widget) noexcept
    {
        if (hovered == widget)
            hovered = nullptr;
        if (dragging == widget)
            clearDrag();
        if (mouseRecipient == widget)
            mouseRecipient = nullptr;
        return --widgets == 0;
    }

    void motion(const Widget* const widget, const Widget::MotionEvent& event, const bool inside)
    {
        beginEvent(event.time, event.absolutePos, 0);
        if (event.leftWindow())
        {
            hovered = nullptr;
            clearDrag();
        }
        else if (inside && !hovered)
        {
            hovered = widget;
        }
    }

    bool mouse(const Widget* const widget, const Widget::MouseEvent& event, const bool inside)
    {
        // Only the buttons mapped by the bridge participate in an ImGui drag.
        const int button = static_cast<int>(event.button);
        const unsigned mask = 1u << (button - 1);
        if (beginEvent(event.time, event.absolutePos, event.press ? button : -button) && dragging)
        {
            mouseRecipient = dragging;
            if (event.press)
                heldButtons |= mask;
            else if (!(heldButtons &= ~mask))
                clearDrag();
        }

        if (inside)
        {
            // Stacking can change without pointer motion: a new press goes to the first widget it is offered to.
            if (!hovered || (event.press && !dragging && !mouseRecipient))
                hovered = widget;
            if (!mouseRecipient && hovered == widget)
            {
                mouseRecipient = widget;
                if (event.press)
                {
                    dragging = widget;
                    heldButtons = mask;
                }
            }
        }
        return widgets == 1 || mouseRecipient == widget;
    }

    template <class SetCursor>
    void update(const Widget* const widget, const ImGuiMouseCursor requested, const ImGuiIO& io,
                const SetCursor& setCursor)
    {
        const Widget* const owner = isVisible(dragging) ? dragging : isVisible(hovered) ? hovered : nullptr;
        if (widgets == 1 || owner == widget)
            native.update(requested, io, setCursor);
        else if (!owner)
            native.release(setCursor);
    }

private:
    static bool isVisible(const Widget* widget) noexcept
    {
        if (!widget || !widget->getTopLevelWidget())
            return false;

        while (widget)
        {
            if (!widget->isVisible())
                return false;
            const auto* const subwidget = dynamic_cast<const SubWidget*>(widget);
            widget = subwidget ? subwidget->getParentWidget() : nullptr;
        }
        return true;
    }

    bool beginEvent(const uint time, const Point<double>& pos, const int button)
    {
        if (pointerKnown && time == pointerTime && pos == pointerPos && button == pointerButton)
            return false;

        // A button can stop at its captured widget even when a lower sibling is
        // hovered. Keep the known hover if the button did not move the pointer.
        if (!pointerKnown || button == 0 || pos != pointerPos || !isVisible(hovered))
            hovered = nullptr;
        pointerKnown = true;
        pointerTime = time;
        pointerPos = pos;
        pointerButton = button;
        mouseRecipient = nullptr;
        if (dragging && !isVisible(dragging))
            clearDrag();
        return true;
    }

    void clearDrag() noexcept
    {
        dragging = nullptr;
        heldButtons = 0;
    }

    ImGuiNativeCursor native;
    const Widget* hovered = nullptr;
    const Widget* dragging = nullptr;
    const Widget* mouseRecipient = nullptr;
    Point<double> pointerPos;
    uint pointerTime = 0;
    int pointerButton = 0;
    unsigned heldButtons = 0;
    unsigned widgets = 0;
    bool pointerKnown = false;
};

END_NAMESPACE_DGL
