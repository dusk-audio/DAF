// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#ifndef DAF_TEST_WINDOW_ICON_CHECKS_HPP
#define DAF_TEST_WINDOW_ICON_CHECKS_HPP

#include "dgl/Application.hpp"
#include "dgl/Window.hpp"

#include <cassert>
#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

#ifdef HAVE_X11
# include <X11/Xatom.h>
# include <X11/Xlib.h>
# include <climits>
#elif defined(_WIN32)
# include <windows.h>
#endif

// Window::setIcon() and Window::setDefaultIcon(), read back from the window as the taskbar would

namespace WindowIconChecks {

using DGL_NAMESPACE::Application;
using DGL_NAMESPACE::WindowIcon;
using IconWindow = DGL_NAMESPACE::Window; // not to be confused with X11's

// One size of a picture whose every pixel differs from its neighbours, so that a picture that is turned
// over, shifted or in the wrong colour order does not pass for the right one. One corner is transparent.
struct Picture
{
    uint size;
    std::vector<uchar> pixels;

    Picture(const uint size, const uchar blue) : size(size), pixels(size * size * 4)
    {
        for (uint y = 0; y < size; ++y)
        {
            for (uint x = 0; x < size; ++x)
            {
                uchar* const pixel = &pixels[(y * size + x) * 4];
                pixel[0] = static_cast<uchar>(x * 3);
                pixel[1] = static_cast<uchar>(y * 5);
                pixel[2] = blue;
                pixel[3] = isTransparent(x, y) ? 0 : static_cast<uchar>(255 - x);
            }
        }
    }

    WindowIcon icon() const { return { size, size, pixels.data() }; }

    bool isTransparent(const uint x, const uint y) const { return x + 2 * y < size / 2; }

    uint32_t argb(const uint x, const uint y) const
    {
        const uchar* const pixel = &pixels[(y * size + x) * 4];
        return static_cast<uint32_t>(pixel[3]) << 24 | static_cast<uint32_t>(pixel[0]) << 16
             | static_cast<uint32_t>(pixel[1]) << 8 | pixel[2];
    }
};

// ARGB pictures as they are found on the window, the smallest first
struct Found
{
    uint width, height;
    std::vector<uint32_t> pixels;
    std::vector<uint32_t> mask; // only on Windows, 0 where the picture is not transparent
};

inline bool matches(const Found& found, const Picture& picture)
{
    if (found.width != picture.size || found.height != picture.size)
        return false;
    for (uint y = 0; y < picture.size; ++y)
        for (uint x = 0; x < picture.size; ++x)
            if (found.pixels[y * picture.size + x] != picture.argb(x, y)
                || (! found.mask.empty() && (found.mask[y * picture.size + x] != 0) != picture.isTransparent(x, y)))
                return false;
    return true;
}

#ifdef HAVE_X11
inline std::vector<Found> read(const IconWindow& window)
{
    Display* const display = XOpenDisplay(nullptr);
    assert(display);

    Atom type = None;
    int format = 0;
    unsigned long count = 0, left = 0;
    unsigned char* data = nullptr;
    XGetWindowProperty(display, static_cast<::Window>(window.getNativeWindowHandle()),
                       XInternAtom(display, "_NET_WM_ICON", False), 0, LONG_MAX, False, XA_CARDINAL,
                       &type, &format, &count, &left, &data);

    std::vector<Found> result;
    const unsigned long* const values = reinterpret_cast<const unsigned long*>(data);
    for (unsigned long at = 0; type == XA_CARDINAL && format == 32 && at + 2 < count;)
    {
        Found found = { static_cast<uint>(values[at]), static_cast<uint>(values[at + 1]), {}, {} };
        at += 2;
        assert(at + found.width * found.height <= count);
        found.pixels.assign(values + at, values + at + found.width * found.height);
        at += found.width * found.height;
        result.push_back(found);
    }

    if (data)
        XFree(data);
    XCloseDisplay(display);
    return result;
}
#elif defined(_WIN32)
inline std::vector<Found> read(const IconWindow& window)
{
    std::vector<Found> result;
    const HWND hwnd = reinterpret_cast<HWND>(window.getNativeWindowHandle());
    const WPARAM kinds[] = { ICON_SMALL, ICON_BIG };
    for (const WPARAM kind : kinds)
    {
        const HICON icon = reinterpret_cast<HICON>(SendMessageW(hwnd, WM_GETICON, kind, 0));
        if (! icon)
            continue;

        ICONINFO info = {};
        BITMAP bitmap = {};
        assert(GetIconInfo(icon, &info) && info.fIcon);
        assert(GetObjectW(info.hbmColor, sizeof(bitmap), &bitmap));

        Found found = { static_cast<uint>(bitmap.bmWidth), static_cast<uint>(bitmap.bmHeight), {}, {} };
        found.pixels.resize(found.width * found.height);
        found.mask.resize(found.pixels.size());
        BITMAPINFO header = {};
        header.bmiHeader.biSize = sizeof(header.bmiHeader);
        header.bmiHeader.biWidth = bitmap.bmWidth;
        header.bmiHeader.biHeight = -bitmap.bmHeight;
        header.bmiHeader.biPlanes = 1;
        header.bmiHeader.biBitCount = 32;
        const HDC screen = GetDC(nullptr);
        assert(GetDIBits(screen, info.hbmColor, 0, found.height, found.pixels.data(), &header, DIB_RGB_COLORS));
        assert(GetDIBits(screen, info.hbmMask, 0, found.height, found.mask.data(), &header, DIB_RGB_COLORS));
        ReleaseDC(nullptr, screen);
        DeleteObject(info.hbmColor);
        DeleteObject(info.hbmMask);
        result.push_back(found);
    }
    return result;
}
#endif

#if defined(HAVE_X11) || defined(_WIN32)
// The X11 requests of the window and of the reader travel on two connections, so give them a moment.
inline bool shows(const IconWindow& window, const std::vector<const Picture*>& expected)
{
    for (int attempt = 0; attempt < 100; ++attempt)
    {
        const std::vector<Found> found(read(window));
        bool same = found.size() == expected.size();
        for (size_t i = 0; same && i < found.size(); ++i)
            same = matches(found[i], *expected[i]);
        if (same)
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}
#endif

inline void check(Application& app)
{
    const Picture tiny(16, 10), medium(48, 20), large(128, 30), other(64, 40);

    IconWindow window(app);

    // every size that cannot be an icon is refused
    const Picture tooLarge(1025, 0);
    assert(! window.setIcon({ { 16, 15, tiny.pixels.data() } }));
    assert(! window.setIcon({ { 0, 0, tiny.pixels.data() } }));
    assert(! window.setIcon({ { 16, 16, nullptr } }));
    assert(! window.setIcon({ tiny.icon(), tooLarge.icon() }));
    assert(! IconWindow::setDefaultIcon({ { 16, 15, tiny.pixels.data() } }));

#if defined(HAVE_X11) || defined(_WIN32)
   #ifdef _WIN32
    // Windows is given one icon of each kind, the smallest size that is large enough at the window's scale
    const double scale = window.getScaleFactor();
    const Picture* const sizes[] = { &tiny, &medium, &large };
    const auto fit = [&](const double wanted) {
        for (const Picture* const size : sizes)
            if (size->size >= wanted * scale)
                return size;
        return &large;
    };
    const std::vector<const Picture*> all = { fit(16), fit(32) };
    const std::vector<const Picture*> one = { &other, &other };
   #else
    const std::vector<const Picture*> all = { &tiny, &medium, &large };
    const std::vector<const Picture*> one = { &other };
   #endif
    const std::vector<const Picture*> none;

    assert(shows(window, none));
    {
        // the order does not matter, and the pixels are copied
        Picture passing(large);
        assert(window.setIcon({ passing.icon(), tiny.icon(), medium.icon() }));
        passing.pixels.assign(passing.pixels.size(), 0);
    }
    assert(shows(window, all));
    assert(! window.setIcon({ { 16, 15, tiny.pixels.data() } }));
    assert(shows(window, all));

    // another icon while the window is open
    window.setSize(120, 90);
    window.show();
    app.idle();
    assert(window.setIcon({ other.icon() }));
    assert(shows(window, one));
    assert(window.setIcon({}));
    assert(shows(window, none));

    // the default is for windows that open later, and for one that gives up its own icon
    {
        Picture passing(other);
        assert(IconWindow::setDefaultIcon({ passing.icon() }));
        passing.pixels.assign(passing.pixels.size(), 0);
    }
    assert(shows(window, none));
    {
        IconWindow later(app);
        assert(shows(later, one));
        IconWindow dialog(app, later);
        assert(shows(dialog, one));
        assert(later.setIcon({ tiny.icon(), medium.icon(), large.icon() }));
        assert(shows(later, all));
        assert(shows(dialog, one));
        assert(later.setIcon({}));
        assert(shows(later, one));

        IconWindow embedded(app, later.getNativeWindowHandle(), 40, 30, 1.0, false);
        assert(shows(embedded, none));
        assert(! embedded.setIcon({ tiny.icon() }));
        assert(shows(embedded, none));
    }

    assert(IconWindow::setDefaultIcon({}));
    IconWindow last(app);
    assert(shows(last, none));
    window.close();
#else
    // the application has an icon there, its windows have none
    assert(! window.setIcon({ tiny.icon(), medium.icon(), large.icon() }));
    assert(! window.setIcon({}));
    assert(IconWindow::setDefaultIcon({ other.icon() }));
    IconWindow later(app);
    assert(IconWindow::setDefaultIcon({}));
#endif
}

}

#endif
