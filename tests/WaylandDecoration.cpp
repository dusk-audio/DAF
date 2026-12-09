// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#undef NDEBUG

#include "dgl/Application.hpp"
#include "dgl/OpenGL.hpp"
#include "dgl/StandaloneWindow.hpp"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <wayland-client.h>

#include "wayland-decoration-test.h"

namespace {

using namespace DGL_NAMESPACE;

class DecoratedWindow : public StandaloneWindow
{
public:
    explicit DecoratedWindow(Application& app) : StandaloneWindow(app)
    {
        setTitle("DAF window decoration test");
        setResizable(true);
        setSize(400, 300);
        assert(setWindowGeometryInsets(8, 12, 10, 14));
        done();
    }

    unsigned decorationChanges = 0;
    unsigned stateChanges = 0;
    bool reportedMaximized = false;
    bool reportedFullscreen = false;
    bool reportedRestored = false;
    unsigned pointerExits = 0;
    uint32_t lastPressSerial = 0;
    DafDecorationRequest nextRequest = DAF_TEST_MOVE;

protected:
    void onDisplay() override
    {
        glClearColor(0.2f, 0.4f, 0.3f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    }

    void onDecorationModeChanged(const DecorationMode mode) override
    {
        assert(mode == DecorationMode::Undecorated);
        assert(getDecorationMode() == mode);
        ++decorationChanges;
    }

    void onWindowStateChanged() override
    {
        assert(!isMinimized());
        reportedMaximized = isMaximized();
        reportedFullscreen = isFullscreen();
        reportedRestored = isRestored();
        ++stateChanges;
    }

    bool onMouse(const MouseEvent& event) override
    {
        if (!event.press) {
            assert(event.serial == 0);
            return true;
        }

        assert(event.serial != 0 && event.serial != lastPressSerial);
        assert(event.pos.getX() == 32 && event.pos.getY() == 32);
        if (lastPressSerial != 0)
            assert(!beginInteractiveMove(lastPressSerial));
        assert(!beginInteractiveResize(static_cast<ResizeEdge>(3), event.serial));
        switch (nextRequest) {
        case DAF_TEST_MOVE:
            assert(beginInteractiveMove(event.serial));
            break;
        case DAF_TEST_RESIZE:
            assert(beginInteractiveResize(ResizeEdge::BottomRight, event.serial));
            break;
        case DAF_TEST_MENU:
            assert(showWindowMenu(event.serial, int(event.pos.getX()), int(event.pos.getY())));
            break;
        }
        assert(!beginInteractiveMove(event.serial));
        lastPressSerial = event.serial;
        return true;
    }

    bool onMotion(const MotionEvent& event) override
    {
        if (event.leftWindow())
            ++pointerExits;
        return true;
    }
};

void registryGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t)
{
    if (std::strcmp(interface, dafTestPointer.name) == 0)
        *static_cast<wl_proxy**>(data) = static_cast<wl_proxy*>(wl_registry_bind(registry, name, &dafTestPointer, 1));
}

void registryGlobalRemove(void*, wl_registry*, uint32_t) {}

template<class Predicate>
void waitFor(wl_display* display, Application& app, const char* description, Predicate condition)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
        // The test owns the connection. Read pending events before DAF dispatches its queue.
        assert(wl_display_roundtrip(display) >= 0);
        app.idle();
        if (condition())
            return;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    } while (std::chrono::steady_clock::now() < deadline);
    std::fprintf(stderr, "Timed out waiting for %s\n", description);
    std::abort();
}

void runTest(wl_display* display, wl_proxy* pointer)
{
    Application app{Application::ExternalWaylandDisplay(display)};
    DecoratedWindow window(app);
    window.show();
    waitFor(display, app, "the initial decoration mode and frame", [&] {
        return window.decorationChanges && window.getCompletedDisplayCount();
    });
    assert(window.getDecorationMode() == Window::DecorationMode::Undecorated);
    assert(window.isRestored() && window.stateChanges == 0);

    auto* const surface = reinterpret_cast<wl_surface*>(window.getNativeWindowHandle());
    assert(surface);
    for (const DafDecorationRequest request : {DAF_TEST_MOVE, DAF_TEST_RESIZE, DAF_TEST_MENU}) {
        window.nextRequest = request;
        const uint32_t previousSerial = window.lastPressSerial;
        const unsigned previousExits = window.pointerExits;
        wl_proxy_marshal_flags(pointer, DAF_TEST_PRESS, nullptr, 1, 0, surface, uint32_t(request));
        waitFor(display, app, "a Wayland pointer press", [&] { return window.lastPressSerial != previousSerial; });
        wl_proxy_marshal_flags(pointer, DAF_TEST_VERIFY_AND_RELEASE, nullptr, 1, 0);
        // Weston rejects this fixture request if it did not see the expected xdg_toplevel request.
        assert(wl_display_roundtrip(display) >= 0);
        app.idle();
        if (request != DAF_TEST_MENU) {
            // Weston takes a pointer grab for moves and resizes, which can consume the release.
            waitFor(display, app, "the pointer leaving for a compositor grab", [&] {
                return window.pointerExits > previousExits;
            });
        }
    }

    const auto normalSize = window.getSize();
    const auto normalFrame = window.getCompletedDisplayCount();
    // Weston's maximized geometry must take precedence over the fixed-size hint.
    window.setResizable(false);
    assert(window.maximize());
    waitFor(display, app, "a maximized frame", [&] {
        return window.isMaximized() && window.getSize() != normalSize
            && window.getCompletedDisplayCount() > normalFrame;
    });
    assert(window.stateChanges == 1 && window.reportedMaximized && !window.reportedRestored);
    assert(window.restore());
    waitFor(display, app, "the restored window size and state", [&] {
        return !window.isMaximized() && window.getSize() == normalSize;
    });
    assert(window.stateChanges == 2 && !window.reportedMaximized && window.reportedRestored);

    const auto restoredFrame = window.getCompletedDisplayCount();
    assert(window.setFullscreen(true));
    waitFor(display, app, "a fullscreen frame", [&] {
        return window.isFullscreen() && window.getCompletedDisplayCount() > restoredFrame;
    });
    assert(window.stateChanges == 3 && window.reportedFullscreen && !window.reportedRestored);

    assert(window.setFullscreen(false));
    waitFor(display, app, "leaving fullscreen", [&] {
        return !window.isFullscreen() && window.getSize() == normalSize;
    });
    assert(window.stateChanges == 4 && !window.reportedFullscreen && window.reportedRestored);

    assert(window.minimize());
    wl_proxy_marshal_flags(pointer, DAF_TEST_VERIFY_MINIMIZED, nullptr, 1, 0);
    assert(wl_display_roundtrip(display) >= 0);
    app.idle();
    assert(!window.isMinimized() && window.stateChanges == 4);

    assert(window.decorationChanges == 1);
    window.close();
}

} // namespace

int main()
{
    wl_display* const display = wl_display_connect(nullptr);
    assert(display);
    wl_proxy* pointer = nullptr;
    wl_registry* const registry = wl_display_get_registry(display);
    const wl_registry_listener listener = {registryGlobal, registryGlobalRemove};
    assert(wl_registry_add_listener(registry, &listener, &pointer) == 0);
    assert(wl_display_roundtrip(display) >= 0);
    assert(pointer && "the Weston decoration test module must be loaded");

    runTest(display, pointer);
    wl_proxy_destroy(pointer);
    wl_registry_destroy(registry);
    wl_display_disconnect(display);
}
