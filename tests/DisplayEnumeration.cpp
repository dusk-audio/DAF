// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#undef NDEBUG

#include "dgl/Application.hpp"
#ifdef __APPLE__
# include <CoreFoundation/CoreFoundation.h>
#endif
#include "dgl/Display.hpp"
#include "ApplicationLoopChecks.hpp"
#include "ApplicationQuitChecks.hpp"
#include "FrameClockChecks.hpp"
#include "WithoutDisplayChecks.hpp"

#include <cassert>

int main()
{
    checkApplicationEventLoop();
    checkApplicationQuitRequests();
    checkApplicationWithoutDisplay();
    DGL_NAMESPACE::Application app(true);
    const auto displays = app.getDisplays();
    assert(!displays.empty());
    for (const DGL_NAMESPACE::DisplayInfo& display : displays)
    {
        assert(display.bounds.getWidth() > 0 && display.bounds.getHeight() > 0);
        assert(display.scaleFactor > 0.0);
    }
    checkFrameCallbacks(app);
}
