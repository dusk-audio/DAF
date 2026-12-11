/*
 * DISTRHO Plugin Framework (DPF)
 * Copyright (C) 2012-2025 Filipe Coelho <falktx@falktx.com>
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

#ifndef DAF_UI_INTERNAL_HPP_INCLUDED
#define DAF_UI_INTERNAL_HPP_INCLUDED

#include "DafUIPrivateData.hpp"

#include <stdexcept>

START_NAMESPACE_DAF

// --------------------------------------------------------------------------------------------------------------------
// UI exporter class

class UIExporter
{
    // ----------------------------------------------------------------------------------------------------------------
    // UI Widget and its private data

    UI* ui;
    UI::PrivateData* uiData;
    bool quitRequested;
    // A toplevel window starts closed, so with a host application only a close after it was shown ends the editor.
    bool windowShown;

    // ----------------------------------------------------------------------------------------------------------------

public:
    // A host application must outlive the exporter. Its owner drives the event loop;
    // exporter idle calls run only this UI's idle work, and quit never quits the host.
    UIExporter(void* const callbacksPtr,
               const uintptr_t winId,
               const double sampleRate,
               const editParamFunc editParamCall,
               const setParamFunc setParamCall,
               const setStateFunc setStateCall,
               const sendNoteFunc sendNoteCall,
               const setSizeFunc setSizeCall,
               const fileRequestFunc fileRequestCall,
               const char* const bundlePath = nullptr,
               void* const dspPtr = nullptr,
               const double scaleFactor = 0.0,
               const DGL_NAMESPACE::Application::Type appType = DGL_NAMESPACE::Application::kTypeAuto,
               const uint32_t bgColor = 0,
               const uint32_t fgColor = 0xffffffff,
               const char* const appClassName = nullptr,
               const DGL_NAMESPACE::Application::WindowSystem appWindowSystem = DAF_UI_WINDOW_SYSTEM,
               DGL_NAMESPACE::Application* const hostApplication = nullptr)
        : ui(nullptr),
          uiData(new UI::PrivateData(appClassName, appType, appWindowSystem, hostApplication)),
          quitRequested(false),
          windowShown(false)
    {
        uiData->sampleRate = sampleRate;
        uiData->bundlePath = bundlePath != nullptr ? strdup(bundlePath) : nullptr;
        uiData->dspPtr = dspPtr;

        uiData->bgColor = bgColor;
        uiData->fgColor = fgColor;
        uiData->scaleFactor = scaleFactor;
        uiData->winId = winId;

        uiData->callbacksPtr            = callbacksPtr;
        uiData->editParamCallbackFunc   = editParamCall;
        uiData->setParamCallbackFunc    = setParamCall;
        uiData->setStateCallbackFunc    = setStateCall;
        uiData->sendNoteCallbackFunc    = sendNoteCall;
        uiData->setSizeCallbackFunc     = setSizeCall;
        uiData->fileRequestCallbackFunc = fileRequestCall;

        UI::PrivateData* const previous = UI::PrivateData::s_nextPrivateData;
        UI::PrivateData::s_nextPrivateData = uiData;
        try
        {
            ui = createUI();
            if (ui == nullptr)
                throw std::runtime_error("UI factory returned null");

            uiData->window->leaveContext();
            UI::PrivateData::s_nextPrivateData = previous;
            uiData->initializing = false;
            uiData->window->reconcileWidgetSize();
        }
        catch (...)
        {
            UI::PrivateData::s_nextPrivateData = previous;
            if (uiData->window != nullptr)
            {
                uiData->window->close();
                // A throwing UI constructor still holds the construction context.
                if (ui != nullptr)
                    uiData->window->enterContextForDeletion();
            }
            delete ui;
            delete uiData;
            throw;
        }
    }

    ~UIExporter()
    {
        quit();
        uiData->window->enterContextForDeletion();
        delete ui;
        delete uiData;
    }

    // -------------------------------------------------------------------

    uint getWidth() const noexcept
    {
        return uiData->window->getWidth();
    }

    uint getHeight() const noexcept
    {
        return uiData->window->getHeight();
    }

    double getScaleFactor() const noexcept
    {
        return uiData->window->getScaleFactor();
    }

    uint64_t getCompletedDisplayCount() const noexcept
    {
        return uiData->window->getCompletedDisplayCount();
    }

    bool getGeometryConstraints(uint& minimumWidth, uint& minimumHeight, bool& keepAspectRatio) const noexcept
    {
        const DGL_NAMESPACE::Size<uint> size(uiData->window->getGeometryConstraints(keepAspectRatio));
        minimumWidth = size.getWidth();
        minimumHeight = size.getHeight();
        return true;
    }

    bool isResizable() const noexcept
    {
        return uiData->window->isResizable();
    }

    bool isVisible() const noexcept
    {
        return uiData->window->isVisible();
    }

    uintptr_t getNativeWindowHandle() const noexcept
    {
        return uiData->window->getNativeWindowHandle();
    }

   #ifdef DGL_RUNTIME_BACKEND
    bool isX11() const noexcept
    {
        return uiData->app.getWindowSystem() == DGL_NAMESPACE::Application::kWindowSystemX11;
    }
   #endif

    uint getBackgroundColor() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(uiData != nullptr, 0);

        return uiData->bgColor;
    }

    uint getForegroundColor() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(uiData != nullptr, 0xffffffff);

        return uiData->fgColor;
    }

    // -------------------------------------------------------------------

    uint32_t getParameterOffset() const noexcept
    {
        DAF_SAFE_ASSERT_RETURN(uiData != nullptr, 0);

        return uiData->parameterOffset;
    }

    // -------------------------------------------------------------------

    void parameterChanged(const uint32_t index, const float value)
    {
        DAF_SAFE_ASSERT_RETURN(ui != nullptr,);

        ui->parameterChanged(index, value);
    }

   #if DAF_PLUGIN_WANT_PROGRAMS
    void programLoaded(const uint32_t index)
    {
        DAF_SAFE_ASSERT_RETURN(ui != nullptr,);

        ui->programLoaded(index);
    }
   #endif

   #if DAF_PLUGIN_WANT_STATE
    void stateChanged(const char* const key, const char* const value)
    {
        DAF_SAFE_ASSERT_RETURN(ui != nullptr,);
        DAF_SAFE_ASSERT_RETURN(key != nullptr && key[0] != '\0',);
        DAF_SAFE_ASSERT_RETURN(value != nullptr,);

        ui->stateChanged(key, value);
    }
   #endif

    // -------------------------------------------------------------------

   #if DAF_UI_IS_STANDALONE
    void exec(DGL_NAMESPACE::IdleCallback* const cb)
    {
        DAF_SAFE_ASSERT_RETURN(cb != nullptr,);
        DAF_SAFE_ASSERT_RETURN(uiData->ownedApp != nullptr,);

        setWindowVisible(true);
        uiData->window->focus();
        uiData->app.addIdleCallback(cb);
        uiData->app.exec(30);
        uiData->app.removeIdleCallback(cb);
    }

    void exec_idle()
    {
        DAF_SAFE_ASSERT_RETURN(ui != nullptr, );

       #if DAF_UI_USE_WEB_VIEW
        if (uiData->webview != nullptr)
        {
           #ifdef DAF_OS_WINDOWS
            UI::PrivateData::webViewDispatchThreadMessages();
           #endif
            webViewIdle(uiData->webview);
        }
       #endif

        ui->uiIdle();
        if (uiData->ownedApp != nullptr)
            uiData->ownedApp->repaintIfNeeeded();
    }

    void showAndFocus()
    {
        setWindowVisible(true);
        uiData->window->focus();
    }
   #endif

    bool plugin_idle()
    {
        DAF_SAFE_ASSERT_RETURN(ui != nullptr, false);

        if (quitRequested)
            return false;
        if (uiData->ownedApp != nullptr)
            uiData->ownedApp->idle();

       #if DAF_UI_USE_WEB_VIEW
        if (uiData->webview != nullptr)
            webViewIdle(uiData->webview);
       #endif

        ui->uiIdle();
        if (uiData->ownedApp != nullptr)
        {
            uiData->ownedApp->repaintIfNeeeded();
            return ! uiData->app.isQuitting();
        }
        const bool closed = uiData->window->isClosed();
        windowShown |= ! closed;
        return ! (windowShown && closed);
    }

    void focus()
    {
        uiData->window->focus();
    }

    void quit()
    {
        quitRequested = uiData->ownedApp == nullptr;
        uiData->window->close();
        if (uiData->ownedApp != nullptr)
            uiData->ownedApp->quit();
        else if (uiData->window->isEmbed())
            uiData->window->setEmbeddedVisible(false);
    }

    void repaint()
    {
        uiData->window->repaint();
    }

    // For a host that shows something of its own over this editor, see Window::setHostCover.
    void setHostCover(const float alpha, const bool blocksInput) noexcept
    {
        uiData->window->setHostCover(alpha, blocksInput);
    }

    uint32_t takeHostCoverPresses() noexcept
    {
        return uiData->window->takeHostCoverPresses();
    }

    // The plugin instance is gone: getPluginInstancePointer() returns nullptr from now on. Any thread.
    void clearPluginInstancePointer() noexcept
    {
        uiData->dspPtr.store(nullptr, std::memory_order_relaxed);
    }

    // -------------------------------------------------------------------

   #if defined(DAF_OS_MAC) || defined(DAF_OS_WINDOWS)
    void idleFromNativeIdle()
    {
        DAF_SAFE_ASSERT_RETURN(ui != nullptr,);

        if (quitRequested)
            return;
        if (uiData->ownedApp != nullptr)
            uiData->ownedApp->triggerIdleCallbacks();

       #if DAF_UI_USE_WEB_VIEW
        if (uiData->webview != nullptr)
            webViewIdle(uiData->webview);
       #endif

        ui->uiIdle();
        if (uiData->ownedApp != nullptr)
            uiData->ownedApp->repaintIfNeeeded();
    }

    void addIdleCallbackForNativeIdle(DGL_NAMESPACE::IdleCallback* const cb, const uint timerFrequencyInMs)
    {
        uiData->window->addIdleCallback(cb, timerFrequencyInMs);
    }

    void removeIdleCallbackForNativeIdle(DGL_NAMESPACE::IdleCallback* const cb)
    {
        uiData->window->removeIdleCallback(cb);
    }
   #endif

    // -------------------------------------------------------------------

    void setWindowOffset(const int x, const int y)
    {
        uiData->window->setOffset(x, y);
    }

    // setWindowOffset only moves a top-level window. An embedded editor is positioned inside its
    // host parent through this instead, e.g. to centre it in a parent larger than the editor.
    bool setWindowEmbeddedOffset(const int x, const int y)
    {
        return uiData->window->setEmbeddedOffset(x, y);
    }

    bool setWindowEmbeddedVisible(const bool visible)
    {
        return uiData->window->setEmbeddedVisible(visible);
    }

    bool setWindowEmbeddedSurfaceGeometry(const int x, const int y, const uint width, const uint height,
                                          const double userScale)
    {
        return uiData->window->setEmbeddedSurfaceGeometry(x, y, width, height, userScale);
    }

    // NOTE: AU has no size request/negotiation, but hosts do resize the parent view on their own
   #if DAF_UI_USES_SIZE_REQUEST || defined(DAF_PLUGIN_TARGET_AU)
    void setWindowSizeFromHost(const uint width, const uint height)
    {
        uiData->window->setSizeFromHost(width, height);
    }
   #endif

    void setWindowTitle(const char* const uiTitle)
    {
        uiData->window->setTitle(uiTitle);
    }

    void setWindowTransientWinId(const uintptr_t transientParentWindowHandle)
    {
        uiData->window->setTransientParent(transientParentWindowHandle);
    }

    bool setWindowVisible(const bool yesNo)
    {
        if (yesNo)
        {
            quitRequested = false;
            windowShown = true;
        }
        uiData->window->setVisible(yesNo);

        return ! quitRequested && (uiData->ownedApp != nullptr ? ! uiData->app.isQuitting()
                                                              : ! uiData->window->isClosed());
    }

    bool handlePluginKeyboardVST(const bool press, const bool special, const uint keychar, const uint keycode, const uint16_t mods)
    {
        using namespace DGL_NAMESPACE;

       #ifdef DAF_OS_WINDOWS
        // A key the UI declined and the window is sending on to the host right now, handed back
        // through the format: the UI has seen it, and taking it again would loop.
        if (puglWin32IsForwardingKey())
            return false;
       #endif

        const bool deliversChar = press && !special && (mods & (kModifierControl|kModifierAlt|kModifierSuper)) == 0;

        // Hosts may dispatch the same key message to the window as well, which then drops it.
        uiData->window->hostOfferedKey(press, deliversChar);

        Widget::KeyboardEvent ev;
        ev.mod     = mods;
        ev.press   = press;
        ev.key     = keychar;
        ev.keycode = keycode;

        // keyboard events must always be lowercase
        if (ev.key >= 'A' && ev.key <= 'Z')
            ev.key += 'a' - 'A'; // A-Z -> a-z

        const bool ret = ui->onKeyboard(ev);
        uiData->window->hostOfferedKeyUsed(ret);

        if (deliversChar)
        {
            Widget::CharacterInputEvent cev;
            cev.mod       = mods;
            cev.character = keychar;
            cev.keycode   = keycode;

            // if shift modifier is on, convert a-z -> A-Z for character input
            if (cev.character >= 'a' && cev.character <= 'z' && (mods & kModifierShift) != 0)
                cev.character -= 'a' - 'A';

            ui->onCharacterInput(cev);
        }

        return ret;
    }

    // -------------------------------------------------------------------

    void notifyScaleFactorChanged(const double scaleFactor)
    {
        DAF_SAFE_ASSERT_RETURN(ui != nullptr,);
        DAF_SAFE_ASSERT_RETURN(uiData != nullptr,);

        /* Go through the window, as a Wayland configure does, so getScaleFactor() reports the new
           factor and an auto-scaling window is resized to it. A change reaches the UI through
           PluginWindow::onScaleFactorChanged; call the UI directly only when the window already
           had this factor, so it hears about every host notification exactly once. */
        if (uiData->window == nullptr || ! uiData->window->setScaleFactorFromHost(scaleFactor))
            ui->uiScaleFactorChanged(scaleFactor);
    }

    void notifyFocusChanged(const bool focus)
    {
        DAF_SAFE_ASSERT_RETURN(ui != nullptr,);

        ui->uiFocus(focus, DGL_NAMESPACE::kCrossingNormal);
    }

    void setSampleRate(const double sampleRate, const bool doCallback = false)
    {
        DAF_SAFE_ASSERT_RETURN(ui != nullptr,);
        DAF_SAFE_ASSERT_RETURN(uiData != nullptr,);
        DAF_SAFE_ASSERT(sampleRate > 0.0);

        if (d_isEqual(uiData->sampleRate, sampleRate))
            return;

        uiData->sampleRate = sampleRate;

        if (doCallback)
            ui->sampleRateChanged(sampleRate);
    }

    DAF_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(UIExporter)
};

// -----------------------------------------------------------------------

END_NAMESPACE_DAF

#endif // DAF_UI_INTERNAL_HPP_INCLUDED
