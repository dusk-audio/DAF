/*
 * DAF - Dusk Audio Framework
 * Copyright (C) 2026 Dusk Audio
 *
 * Permission to use, copy, modify, and/or distribute this software for any purpose with
 * or without fee is hereby granted, provided that the above copyright notice and this
 * permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES WITH REGARD
 * TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS. IN
 * NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL
 * DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER
 * IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN
 * CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include "tests.hpp"

#include "dgl/EventHandlers.hpp"
#include "dgl/SubWidget.hpp"
#include "dgl/TopLevelWidget.hpp"
#include "dgl/Window.hpp"

// --------------------------------------------------------------------------------------------------------------------

int main()
{
    using DGL_NAMESPACE::Application;
    using DGL_NAMESPACE::KnobEventHandler;
    using DGL_NAMESPACE::SubWidget;
    using DGL_NAMESPACE::TopLevelWidget;
    using DGL_NAMESPACE::Widget;
    using DGL_NAMESPACE::Window;

    Application app(true);
    Window win(app);
    TopLevelWidget tlw(win);
    SubWidget widget(&tlw);
    widget.setSize(100, 100);

    // dragging a log-scale knob up must sweep its whole range, never moving backwards
    {
        KnobEventHandler knob(&widget);
        knob.setRange(1.0f, 100.0f);
        knob.setUsingLogScale(true);
        knob.setValue(1.0f);

        Widget::MouseEvent press;
        press.button = 1;
        press.press = true;
        press.pos = DGL_NAMESPACE::Point<double>(50, 50);
        press.time = 1;
        DAF_ASSERT_EQUAL(knob.mouseEvent(press), true, "knob takes the press");

        float last = knob.getValue();

        for (int y = 49; y >= -250; --y)
        {
            Widget::MotionEvent motion;
            motion.pos = DGL_NAMESPACE::Point<double>(50, y);
            knob.motionEvent(motion);

            const float value = knob.getValue();
            DAF_ASSERT_EQUAL(value < last, false, "log knob moves monotonically while dragged up");
            last = value;
        }

        DAF_ASSERT_SAFE_EQUAL(knob.getValue(), 100.0f, "log knob reaches its maximum");
        DAF_ASSERT_SAFE_EQUAL(knob.getNormalizedValue(), 1.0f, "log knob reaches its maximum");
    }

    // scrolling a stepped knob must not round it out of its range
    {
        KnobEventHandler knob(&widget);
        knob.setRange(0.5f, 1.9f);
        knob.setStep(0.4f);
        knob.setValue(0.6f);

        Widget::ScrollEvent scroll;
        scroll.pos = DGL_NAMESPACE::Point<double>(50, 50);

        scroll.delta = DGL_NAMESPACE::Point<double>(0, -1);
        DAF_ASSERT_EQUAL(knob.scrollEvent(scroll), true, "knob takes the scroll");
        DAF_ASSERT_EQUAL(knob.getValue() < 0.5f, false, "scrolling down stays above the minimum");

        knob.setValue(1.8f);
        scroll.delta = DGL_NAMESPACE::Point<double>(0, 1);
        DAF_ASSERT_EQUAL(knob.scrollEvent(scroll), true, "knob takes the scroll");
        DAF_ASSERT_EQUAL(knob.getValue() > 1.9f, false, "scrolling up stays below the maximum");
    }

   #if !defined(DAF_OS_MAC) && !defined(DAF_OS_WASM)
    // a high-resolution wheel sends a notch in parts, which turn the knob as far as a whole one
    {
        KnobEventHandler knob(&widget);
        knob.setRange(0.0f, 100.0f);
        knob.setValue(50.0f);

        Widget::ScrollEvent scroll;
        scroll.pos = DGL_NAMESPACE::Point<double>(50, 50);
        const auto turn = [&](const double part, const int parts) {
            scroll.delta = DGL_NAMESPACE::Point<double>(0, part);
            for (int i = 0; i < parts; ++i)
                DAF_ASSERT_EQUAL(knob.scrollEvent(scroll), true, "knob takes the scroll");
            return 0;
        };

        if (turn(1.0, 1) != 0)
            return 1;
        const float notch = knob.getValue() - 50.0f;
        DAF_ASSERT_EQUAL(notch > 0.0f, true, "a notch turns the knob");
        knob.setValue(50.0f);
        if (turn(0.125, 7) != 0)
            return 1;
        DAF_ASSERT_SAFE_EQUAL(knob.getValue(), 50.0f, "a part of a notch does not turn it");
        if (turn(0.125, 1) != 0)
            return 1;
        DAF_ASSERT_SAFE_EQUAL(knob.getValue(), 50.0f + notch, "all parts of a notch turn it once");
        if (turn(0.125, 4) != 0 || turn(-0.125, 8) != 0)
            return 1;
        DAF_ASSERT_SAFE_EQUAL(knob.getValue(), 50.0f, "a notch the other way starts anew");
        if (turn(0.6, 5) != 0)
            return 1;
        DAF_ASSERT_SAFE_EQUAL(knob.getValue(), 50.0f + 3.0f * notch, "parts that make three notches turn it three times");
        knob.setValue(50.0f);
        if (turn(0.5, 1) != 0 || turn(1.0, 1) != 0)
            return 1;
        DAF_ASSERT_SAFE_EQUAL(knob.getValue(), 50.0f + notch, "a whole notch after a part turns it once");
        if (turn(0.5, 1) != 0)
            return 1;
        DAF_ASSERT_SAFE_EQUAL(knob.getValue(), 50.0f + 2.0f * notch, "and leaves the part for the next notch");
        if (turn(1.5, 1) != 0 || turn(0.5, 1) != 0)
            return 1;
        DAF_ASSERT_SAFE_EQUAL(knob.getValue(), 50.0f + 4.0f * notch, "what one event has beyond a notch counts as well");
        if (turn(0.5, 1) != 0)
            return 1;
        scroll.precise = true;
        if (turn(0.5, 1) != 0)
            return 1;
        scroll.precise = false;
        DAF_ASSERT_SAFE_EQUAL(knob.getValue(), 50.0f + 5.0f * notch, "a touchpad turns it at once");
        if (turn(0.5, 1) != 0)
            return 1;
        DAF_ASSERT_SAFE_EQUAL(knob.getValue(), 50.0f + 5.0f * notch, "and leaves nothing for the wheel");
    }
   #endif

    return 0;
}

// --------------------------------------------------------------------------------------------------------------------
