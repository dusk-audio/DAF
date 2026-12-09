// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#ifndef DGL_EXTERNAL_EDITOR_WINDOW_HPP_INCLUDED
#define DGL_EXTERNAL_EDITOR_WINDOW_HPP_INCLUDED

#include "Window.hpp"

START_NAMESPACE_DGL

/**
   A top-level window whose content belongs to a plug-in editor or another toolkit.
   DGL supplies the native parent and manages the window. The editor draws in its own child view.
   Use an X11 Application for an XWayland editor when the main Application uses Wayland.
   A native parent is available on X11, Windows, and macOS.
 */
class DAF_API ExternalEditorWindow : public Window
{
public:
    explicit ExternalEditorWindow(Application& app, Window* owner = nullptr);

    /** Pass a resize request from the editor through the window's size limits. */
    bool requestContentSize(uint width, uint height);

    /** Give the keyboard to the editor's native child after attaching it. */
    bool focusContent();

protected:
    /** Accept an editor resize request. The default resizes the window. */
    virtual bool onContentSizeRequest(uint width, uint height);

    /** The native client area changed, reported in pixels after native dispatch. */
    virtual void onContentResized(uint width, uint height);

    /** The native editor container became visible or hidden. */
    virtual void onContentVisibilityChanged(bool visible);

private:
    friend struct Window::PrivateData;
    void onReshape(uint width, uint height) final;
};

END_NAMESPACE_DGL

#endif // DGL_EXTERNAL_EDITOR_WINDOW_HPP_INCLUDED
