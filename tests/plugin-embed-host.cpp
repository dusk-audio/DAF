/*
 * Dusk Audio Framework (DAF)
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

// Embeds a plug-in editor in a DGL ExternalEditorWindow using its native parent.
//
//   plugin-embed-host embedded [vst3=PATH] [clap=PATH]
//   plugin-embed-host edits vst3=PATH
//   plugin-embed-host sizes vst3=PATH
//
// The second one is for the plug-in in tests/edit-at-close, whose editor begins edits as soon as it is connected and
// has not ended all of them when it is closed: by then the host must have heard one end for each begin.
//
// The third one is for a plug-in with DAF_UI_DEFAULT_WIDTH and DAF_UI_DEFAULT_HEIGHT. Its host asks for the size and
// gives its frame that size before it attaches the view, and tells no scale factor by then, as one workstation on
// Windows does: the editor must keep the size that the scale factor of the desktop gives it. Not for macOS, where
// sizes are in points.
//
// Linux also accepts vst2=PATH and clap-wayland=PATH and modes mixed (a Wayland main window with an X11
// editor) and refused (a Wayland compositor with no X server, where an X11 attach must be rejected).

#ifdef _WIN32
# include <windows.h>
#elif defined(__APPLE__)
# include <CoreFoundation/CoreFoundation.h>
#else
# include <dlfcn.h>
#endif

#include "dgl/Application.hpp"
#include "dgl/ExternalEditorWindow.hpp"
#include "clap/entry.h"
#include "clap/ext/gui.h"
#include "clap/ext/timer-support.h"
#include "clap/factory/plugin-factory.h"
#include "travesty/component.h"
#include "travesty/edit_controller.h"
#include "travesty/factory.h"
#include "travesty/host.h"
#include "travesty/message.h"
#include "travesty/view.h"

#ifdef __linux__
// As in DafPluginVST2.cpp, the VST2 ABI names a calling convention GCC does not know.
# ifndef __cdecl
#  define __cdecl
# endif
# include "xaymar-vst2/vst.h"
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

using DGL_NAMESPACE::Application;
using DGL_NAMESPACE::ExternalEditorWindow;
using DGL_NAMESPACE::Window;

struct PluginModule {
    PluginModule(const char* const format, const char* const path)
    {
       #ifdef _WIN32
        handle = LoadLibraryA(path);
        if (handle == nullptr)
            std::fprintf(stderr, "%s: cannot load %s (Windows error %lu)\n", format, path, GetLastError());
       #elif defined(__APPLE__)
        const auto url = CFURLCreateFromFileSystemRepresentation(nullptr,
            reinterpret_cast<const UInt8*>(path), std::strlen(path), true);
        handle = url != nullptr ? CFBundleCreate(nullptr, url) : nullptr;
        if (url != nullptr)
            CFRelease(url);
        if (handle == nullptr)
            std::fprintf(stderr, "%s: cannot open the bundle %s\n", format, path);
       #else
        handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (handle == nullptr)
            std::fprintf(stderr, "%s: %s\n", format, dlerror());
       #endif
        if (handle == nullptr)
            std::exit(2);
    }

    void* symbol(const char* const name, const bool data = false) const
    {
       #ifdef _WIN32
        (void)data;
        return reinterpret_cast<void*>(GetProcAddress(handle, name));
       #elif defined(__APPLE__)
        const auto key = CFStringCreateWithCString(nullptr, name, kCFStringEncodingUTF8);
        void* const result = data ? CFBundleGetDataPointerForName(handle, key)
                                  : CFBundleGetFunctionPointerForName(handle, key);
        CFRelease(key);
        return result;
       #else
        (void)data;
        return dlsym(handle, name);
       #endif
    }

    // Keep plug-in code mapped until exit, including Cocoa classes registered by the editor.
   #ifdef _WIN32
    HMODULE handle;
   #elif defined(__APPLE__)
    CFBundleRef handle;
   #else
    void* handle;
   #endif
};

static ExternalEditorWindow* sEditor = nullptr;

// how embedVst3 sizes the frame and the view before it attaches the view, and the sizes it finds ("sizes")
struct Sizing {
    const char* scaleBefore; // DAF_SCALE_FACTOR as the host asks for the size
    const char* scaleAttach; // and as it attaches the view
    float scaleTold;         // the one the host tells in between, before it asks for the size again (0 for none)
    int extraWidth;          // the host's own choice on top of the size it got
    enum { kResizes, kRefuses, kResizesAndRefuses } answer; // what the host does when asked for another size
    v3_view_rect asked, resized, after;
};
static Sizing* sSizing = nullptr;

static void setDesktopScale(const char* const scale)
{
   #ifdef _WIN32
    _putenv_s("DAF_SCALE_FACTOR", scale);
   #else
    setenv("DAF_SCALE_FACTOR", scale, 1);
   #endif
}

static bool resizeEditor(const uint32_t width, const uint32_t height)
{
    if (sEditor == nullptr)
        return true;

   #ifdef __APPLE__
    const double scale = sEditor->getScaleFactor();
    return sEditor->requestContentSize(static_cast<uint>(std::lround(width * scale)),
                                       static_cast<uint>(std::lround(height * scale)));
   #else
    return sEditor->requestContentSize(width, height);
   #endif
}

// --------------------------------------------------------------------------------------------------------------------
// VST2 (Linux regression coverage)

#ifdef __linux__
static intptr_t vst2HostCallback(vst_effect*, const VST_HOST_OPCODE opcode, int32_t, int64_t, void*, float)
{
    // the host's VST version, without which a plugin refuses to load
    return opcode == VST_HOST_OPCODE_01 ? 2400 : 0;
}

static bool embedVst2(const char* const path, const uintptr_t parent)
{
    const PluginModule module("VST2", path);
    typedef vst_effect* (*VSTPluginMain)(vst_host_callback);
    const VSTPluginMain entry = reinterpret_cast<VSTPluginMain>(module.symbol("VSTPluginMain"));
    vst_effect* const effect = entry != nullptr ? entry(vst2HostCallback) : nullptr;
    if (effect == nullptr)
    {
        fprintf(stderr, "VST2: %s has no plugin\n", path);
        exit(2);
    }

    effect->control(effect, VST_EFFECT_OPCODE_CREATE, 0, 0, nullptr, 0.0f);

    const bool embedded = effect->control(effect, VST_EFFECT_OPCODE_WINDOW_CREATE, 0, 0,
                                          reinterpret_cast<void*>(parent), 0.0f) != 0;
    if (embedded)
    {
        if (sEditor != nullptr)
            sEditor->focusContent();
        effect->control(effect, VST_EFFECT_OPCODE_WINDOW_DESTROY, 0, 0, nullptr, 0.0f);
    }

    effect->control(effect, VST_EFFECT_OPCODE_DESTROY, 0, 0, nullptr, 0.0f);
    return embedded;
}
#endif

// --------------------------------------------------------------------------------------------------------------------
// VST3
//
// The VST3 host application, component handler, editor frame, and Linux run loop used during attachment.
// Each object is a pointer to its static function table, and lives as long as the process, so references are
// not counted. The messages that the host application makes are counted (see HostMessage).

static v3_host_application_cpp sHostApplicationTable;
static v3_component_handler_cpp sComponentHandlerTable;
static v3_plugin_frame_cpp sPluginFrameTable;
static v3_run_loop_cpp sRunLoopTable;

static void* sHostApplication = &sHostApplicationTable;
static void* sComponentHandler = &sComponentHandlerTable;
static void* sPluginFrame = &sPluginFrameTable;
static void* sRunLoop = &sRunLoopTable;

// what the component handler heard, by parameter
struct Edits { int begins, values, ends; };
static std::map<v3_param_id, Edits> sEdits;

// set while the editor of tests/edit-at-close closes
static v3_edit_controller** sClosing;
static bool sActWhileClosing;

static uint32_t V3_API v3NoRefCount(void*)
{
    return 1;
}

static v3_result V3_API v3NoInterface(void*, const v3_tuid, void** const obj)
{
    *obj = nullptr;
    return V3_NO_INTERFACE;
}

// A message, through which a view and its controller talk to each other, with its attributes. A pointer to either
// is one to its first member, the table.
struct HostAttributes {
    const v3_attribute_list_cpp* table;
    std::map<std::string, int64_t> integers;
    std::map<std::string, double> floats;
    std::map<std::string, std::vector<int16_t>> strings;
    std::map<std::string, std::vector<uint8_t>> binaries;

    HostAttributes();
    static HostAttributes& of(void* const self) { return *static_cast<HostAttributes*>(self); }
};

struct HostMessage {
    const v3_message_cpp* table;
    uint32_t references;
    std::string id;
    HostAttributes attributes;

    HostMessage();
    static HostMessage& of(void* const self) { return *static_cast<HostMessage*>(self); }
};

template <typename T>
static v3_result findAttribute(const std::map<std::string, T>& values, const char* const id, T* const value)
{
    const typename std::map<std::string, T>::const_iterator it = values.find(id);
    if (it == values.end())
        return V3_INVALID_ARG;
    *value = it->second;
    return V3_OK;
}

static v3_result V3_API attributesSetInt(void* const self, const char* const id, const int64_t value)
{
    HostAttributes::of(self).integers[id] = value;
    return V3_OK;
}

static v3_result V3_API attributesGetInt(void* const self, const char* const id, int64_t* const value)
{
    return findAttribute(HostAttributes::of(self).integers, id, value);
}

static v3_result V3_API attributesSetFloat(void* const self, const char* const id, const double value)
{
    HostAttributes::of(self).floats[id] = value;
    return V3_OK;
}

static v3_result V3_API attributesGetFloat(void* const self, const char* const id, double* const value)
{
    return findAttribute(HostAttributes::of(self).floats, id, value);
}

static v3_result V3_API attributesSetString(void* const self, const char* const id, const int16_t* const string)
{
    const int16_t* end = string;
    while (*end != 0) ++end;
    HostAttributes::of(self).strings[id].assign(string, end + 1);
    return V3_OK;
}

static v3_result V3_API attributesGetString(void* const self, const char* const id,
                                            int16_t* const string, const uint32_t size)
{
    std::vector<int16_t> value;
    if (findAttribute(HostAttributes::of(self).strings, id, &value) != V3_OK || size < sizeof(int16_t))
        return V3_INVALID_ARG;
    const size_t length = std::min<size_t>(value.size(), size / sizeof(int16_t));
    std::copy(value.begin(), value.begin() + length, string);
    string[length - 1] = 0;
    return V3_OK;
}

static v3_result V3_API attributesSetBinary(void* const self, const char* const id,
                                            const void* const data, const uint32_t size)
{
    const uint8_t* const bytes = static_cast<const uint8_t*>(data);
    HostAttributes::of(self).binaries[id].assign(bytes, bytes + size);
    return V3_OK;
}

static v3_result V3_API attributesGetBinary(void* const self, const char* const id,
                                            const void** const data, uint32_t* const size)
{
    const std::map<std::string, std::vector<uint8_t>>& binaries = HostAttributes::of(self).binaries;
    const std::map<std::string, std::vector<uint8_t>>::const_iterator it = binaries.find(id);
    if (it == binaries.end())
        return V3_INVALID_ARG;
    *data = it->second.data();
    *size = static_cast<uint32_t>(it->second.size());
    return V3_OK;
}

HostAttributes::HostAttributes()
{
    static const v3_attribute_list_cpp functions = [] {
        v3_attribute_list_cpp t = {};
        t.query_interface = v3NoInterface;
        t.ref = t.unref = v3NoRefCount;
        t.attrlist.set_int = attributesSetInt;
        t.attrlist.get_int = attributesGetInt;
        t.attrlist.set_float = attributesSetFloat;
        t.attrlist.get_float = attributesGetFloat;
        t.attrlist.set_string = attributesSetString;
        t.attrlist.get_string = attributesGetString;
        t.attrlist.set_binary = attributesSetBinary;
        t.attrlist.get_binary = attributesGetBinary;
        return t;
    }();
    table = &functions;
}

static uint32_t V3_API messageRef(void* const self)
{
    return ++HostMessage::of(self).references;
}

static uint32_t V3_API messageUnref(void* const self)
{
    const uint32_t left = --HostMessage::of(self).references;
    if (left == 0)
        delete &HostMessage::of(self);
    return left;
}

static const char* V3_API messageGetId(void* const self)
{
    return HostMessage::of(self).id.c_str();
}

static void V3_API messageSetId(void* const self, const char* const id)
{
    HostMessage::of(self).id = id;
}

static v3_attribute_list** V3_API messageGetAttributes(void* const self)
{
    return reinterpret_cast<v3_attribute_list**>(&HostMessage::of(self).attributes);
}

HostMessage::HostMessage()
    : references(1)
{
    static const v3_message_cpp functions = [] {
        v3_message_cpp t = {};
        t.query_interface = v3NoInterface;
        t.ref = messageRef;
        t.unref = messageUnref;
        t.msg.get_message_id = messageGetId;
        t.msg.set_message_id = messageSetId;
        t.msg.get_attributes = messageGetAttributes;
        return t;
    }();
    table = &functions;
}

static v3_result V3_API handlerBeginEdit(void*, const v3_param_id id)
{
    ++sEdits[id].begins;
    return V3_OK;
}

static v3_result V3_API handlerPerformEdit(void*, const v3_param_id id, double)
{
    ++sEdits[id].values;
    return V3_OK;
}

static v3_result V3_API handlerEndEdit(void*, const v3_param_id id)
{
    ++sEdits[id].ends;
    if (sClosing != nullptr) // EDIT_AT_CLOSE_ACT in tests/edit-at-close/DafPluginInfo.h
        v3_cpp_obj(sClosing)->set_parameter_normalised(sClosing, id, 1.0);
    return V3_OK;
}

static v3_result V3_API handlerRestartComponent(void*, int32_t)
{
    return V3_OK;
}

static v3_result V3_API hostApplicationQueryInterface(void* const self, const v3_tuid iid, void** const obj)
{
    if (v3_tuid_match(iid, v3_funknown_iid) || v3_tuid_match(iid, v3_host_application_iid))
    {
        *obj = self;
        return V3_OK;
    }

    *obj = nullptr;
    return V3_NO_INTERFACE;
}

static v3_result V3_API pluginFrameQueryInterface(void* const self, const v3_tuid iid, void** const obj)
{
    if (v3_tuid_match(iid, v3_funknown_iid) || v3_tuid_match(iid, v3_plugin_frame_iid))
    {
        *obj = self;
        return V3_OK;
    }

    if (v3_tuid_match(iid, v3_run_loop_iid))
    {
        *obj = &sRunLoop;
        return V3_OK;
    }

    *obj = nullptr;
    return V3_NO_INTERFACE;
}

static v3_result V3_API runLoopQueryInterface(void* const self, const v3_tuid iid, void** const obj)
{
    if (v3_tuid_match(iid, v3_funknown_iid) || v3_tuid_match(iid, v3_run_loop_iid))
    {
        *obj = self;
        return V3_OK;
    }

    *obj = nullptr;
    return V3_NO_INTERFACE;
}

static v3_result V3_API vst3HostGetName(void*, v3_str_128 name)
{
    const char hostName[] = "plugin-embed-host";
    for (size_t i = 0; i < sizeof(hostName); ++i)
        name[i] = hostName[i];
    return V3_OK;
}

static v3_result V3_API vst3HostCreateInstance(void*, v3_tuid classId, v3_tuid, void** const obj)
{
    *obj = v3_tuid_match(classId, v3_message_iid) ? new HostMessage : nullptr;
    return *obj != nullptr ? V3_OK : V3_NOT_IMPLEMENTED;
}

static v3_result V3_API vst3HostResize(void*, v3_plugin_view** const view, v3_view_rect* const rect)
{
    if (sSizing != nullptr)
    {
        sSizing->resized = *rect;
        if (sSizing->answer == Sizing::kRefuses)
            return V3_FALSE;
        v3_cpp_obj(view)->on_size(view, rect);
        if (sSizing->answer == Sizing::kResizesAndRefuses)
            return V3_FALSE;
    }

    const auto width = rect->right - rect->left;
    const auto height = rect->bottom - rect->top;
    return width > 0 && height > 0 && resizeEditor(static_cast<uint32_t>(width), static_cast<uint32_t>(height))
         ? V3_OK : V3_FALSE;
}

static v3_result V3_API vst3RegisterEvent(void*, v3_event_handler**, int) { return V3_OK; }
static v3_result V3_API vst3UnregisterEvent(void*, v3_event_handler**) { return V3_OK; }
static v3_result V3_API vst3RegisterTimer(void*, v3_timer_handler**, uint64_t) { return V3_OK; }
static v3_result V3_API vst3UnregisterTimer(void*, v3_timer_handler**) { return V3_OK; }

static void setUpVst3Host()
{
    sHostApplicationTable.query_interface = hostApplicationQueryInterface;
    sHostApplicationTable.ref = v3NoRefCount;
    sHostApplicationTable.unref = v3NoRefCount;
    sHostApplicationTable.app.get_name = vst3HostGetName;
    sHostApplicationTable.app.create_instance = vst3HostCreateInstance;

    sComponentHandlerTable.query_interface = v3NoInterface;
    sComponentHandlerTable.ref = v3NoRefCount;
    sComponentHandlerTable.unref = v3NoRefCount;
    sComponentHandlerTable.comp.begin_edit = handlerBeginEdit;
    sComponentHandlerTable.comp.perform_edit = handlerPerformEdit;
    sComponentHandlerTable.comp.end_edit = handlerEndEdit;
    sComponentHandlerTable.comp.restart_component = handlerRestartComponent;

    sPluginFrameTable.query_interface = pluginFrameQueryInterface;
    sPluginFrameTable.ref = v3NoRefCount;
    sPluginFrameTable.unref = v3NoRefCount;
    sPluginFrameTable.frame.resize_view = vst3HostResize;

    sRunLoopTable.query_interface = runLoopQueryInterface;
    sRunLoopTable.ref = v3NoRefCount;
    sRunLoopTable.unref = v3NoRefCount;
    sRunLoopTable.loop.register_event_handler = vst3RegisterEvent;
    sRunLoopTable.loop.unregister_event_handler = vst3UnregisterEvent;
    sRunLoopTable.loop.register_timer = vst3RegisterTimer;
    sRunLoopTable.loop.unregister_timer = vst3UnregisterTimer;
}

static bool embedVst3(const char* const path, const uintptr_t parent)
{
    const PluginModule module("VST3", path);
   #ifdef _WIN32
    const auto entry = reinterpret_cast<bool (*)()>(module.symbol("InitDll"));
    const auto moduleExit = reinterpret_cast<bool (*)()>(module.symbol("ExitDll"));
    const bool initialized = entry != nullptr && entry();
   #else
    #ifdef __APPLE__
    const char* const entryName = "bundleEntry";
    const char* const exitName = "bundleExit";
    #else
    const char* const entryName = "ModuleEntry";
    const char* const exitName = "ModuleExit";
    #endif
    const auto entry = reinterpret_cast<bool (*)(void*)>(module.symbol(entryName));
    const auto moduleExit = reinterpret_cast<bool (*)()>(module.symbol(exitName));
    const bool initialized = entry != nullptr && entry(module.handle);
   #endif
    const auto getPluginFactory = reinterpret_cast<const void* (*)()>(module.symbol("GetPluginFactory"));
    if (!initialized || getPluginFactory == nullptr || moduleExit == nullptr)
    {
        fprintf(stderr, "VST3: %s does not start as a module\n", path);
        exit(2);
    }

    auto* const factory = static_cast<v3_plugin_factory**>(const_cast<void*>(getPluginFactory()));
    v3_funknown** const host = reinterpret_cast<v3_funknown**>(&sHostApplication);

    // the component, which makes the plugin
    v3_component** component = nullptr;
    for (int32_t i = 0, count = v3_cpp_obj(factory)->num_classes(factory); i < count && component == nullptr; ++i)
    {
        v3_class_info info;
        if (v3_cpp_obj(factory)->get_class_info(factory, i, &info) == V3_OK
            && std::strcmp(info.category, "Audio Module Class") == 0)
            v3_cpp_obj(factory)->create_instance(factory, info.class_id, v3_component_iid,
                                                 reinterpret_cast<void**>(&component));
    }

    if (component == nullptr || v3_cpp_obj_initialize(component, host) != V3_OK)
    {
        fprintf(stderr, "VST3: %s has no component to create\n", path);
        exit(2);
    }

    // the edit controller, from the component itself or from a class of its own
    v3_edit_controller** controller = nullptr;
    const bool combined = v3_cpp_obj_query_interface(component, v3_edit_controller_iid, &controller) == V3_OK;
    if (!combined)
    {
        v3_tuid controllerClassId;
        if (v3_cpp_obj(component)->get_controller_class_id(component, controllerClassId) == V3_OK)
            v3_cpp_obj(factory)->create_instance(factory, controllerClassId, v3_edit_controller_iid,
                                                 reinterpret_cast<void**>(&controller));
    }

    if (controller == nullptr || v3_cpp_obj_initialize(controller, host) != V3_OK)
    {
        fprintf(stderr, "VST3: %s has no edit controller to create\n", path);
        exit(2);
    }

    v3_cpp_obj(controller)->set_component_handler(controller,
                                                  reinterpret_cast<v3_component_handler**>(&sComponentHandler));

    v3_plugin_view** const view = v3_cpp_obj(controller)->create_view(controller, "editor");
    if (view == nullptr)
    {
        fprintf(stderr, "VST3: %s creates no view\n", path);
        exit(2);
    }

    v3_cpp_obj(view)->set_frame(view, reinterpret_cast<v3_plugin_frame**>(&sPluginFrame));

    if (sSizing != nullptr)
    {
        setDesktopScale(sSizing->scaleBefore);
        v3_cpp_obj(view)->get_size(view, &sSizing->asked);
        v3_view_rect frame = sSizing->asked;
        frame.right += sSizing->extraWidth;
        v3_cpp_obj(view)->on_size(view, &frame);
        setDesktopScale(sSizing->scaleAttach);
        v3_plugin_view_content_scale** scale = nullptr;
        if (sSizing->scaleTold != 0.0f
            && v3_cpp_obj_query_interface(view, v3_plugin_view_content_scale_iid, &scale) == V3_OK)
        {
            v3_cpp_obj(scale)->set_content_scale_factor(scale, sSizing->scaleTold);
            v3_cpp_obj_unref(scale);
            v3_cpp_obj(view)->get_size(view, &frame);
        }
    }

    const bool embedded = v3_cpp_obj(view)->attached(view, reinterpret_cast<void*>(parent),
                                                     V3_VIEW_PLATFORM_TYPE_NATIVE) == V3_OK;
    if (embedded)
    {
        if (sSizing != nullptr)
            v3_cpp_obj(view)->get_size(view, &sSizing->after);
        if (sEditor != nullptr)
            sEditor->focusContent();
        sClosing = sActWhileClosing ? controller : nullptr;
        v3_cpp_obj(view)->removed(view);
        sClosing = nullptr;
    }

    // The window has closed, but the host may still hold the view. DAF's
    // final view release disconnects through the controller's connection.
    v3_cpp_obj_terminate(controller);
    const uint32_t controllerRefs = v3_cpp_obj_unref(controller);
    v3_cpp_obj_terminate(component);
    const uint32_t componentRefs = v3_cpp_obj_unref(component);
    if ((combined ? componentRefs : controllerRefs) == 0)
    {
        fprintf(stderr, "VST3: controller destroyed before the view could disconnect\n");
        exit(2);
    }
    v3_cpp_obj_unref(view);
    v3_cpp_obj_unref(factory);
    moduleExit();
    return embedded;
}

// --------------------------------------------------------------------------------------------------------------------
// CLAP
//
// The host forwards size requests to the container. Plug-in timers are not needed for attachment.

static const void* CLAP_ABI clapHostGetExtension(const clap_host_t*, const char* const id)
{
    static const clap_host_gui_t gui = {
        [](const clap_host_t*) {},
        [](const clap_host_t*, uint32_t width, uint32_t height) { return resizeEditor(width, height); },
        [](const clap_host_t*) { return true; },
        [](const clap_host_t*) { return true; },
        [](const clap_host_t*, bool) {},
    };
    static const clap_host_timer_support_t timerSupport = {
        [](const clap_host_t*, uint32_t, clap_id* const timerId) { *timerId = 1; return true; },
        [](const clap_host_t*, clap_id) { return true; },
    };

    if (std::strcmp(id, CLAP_EXT_GUI) == 0)
        return &gui;
    if (std::strcmp(id, CLAP_EXT_TIMER_SUPPORT) == 0)
        return &timerSupport;
    return nullptr;
}

struct ClapInstance {
    const clap_plugin_entry_t* entry;
    const clap_plugin_t* plugin;
    const clap_plugin_gui_t* gui;
};

static ClapInstance loadClap(const char* const path)
{
    const PluginModule module("CLAP", path);
    const auto* const entry = static_cast<const clap_plugin_entry_t*>(module.symbol("clap_entry", true));
    if (entry == nullptr || ! entry->init(path))
    {
        fprintf(stderr, "CLAP: %s does not start as a module\n", path);
        exit(2);
    }

    static const clap_host_t host = {
        CLAP_VERSION, nullptr, "plugin-embed-host", "Dusk Audio", "", "1.0",
        clapHostGetExtension,
        [](const clap_host_t*) {},
        [](const clap_host_t*) {},
        [](const clap_host_t*) {},
    };

    const clap_plugin_factory_t* const factory
        = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    const clap_plugin_descriptor_t* const descriptor
        = factory != nullptr ? factory->get_plugin_descriptor(factory, 0) : nullptr;
    const clap_plugin_t* const plugin
        = descriptor != nullptr ? factory->create_plugin(factory, &host, descriptor->id) : nullptr;
    if (plugin == nullptr || ! plugin->init(plugin))
    {
        fprintf(stderr, "CLAP: %s has no plugin to create\n", path);
        exit(2);
    }

    const clap_plugin_gui_t* const gui = static_cast<const clap_plugin_gui_t*>(plugin->get_extension(plugin, CLAP_EXT_GUI));
    if (gui == nullptr)
    {
        fprintf(stderr, "CLAP: %s has no UI\n", path);
        exit(2);
    }

    return { entry, plugin, gui };
}

static void unloadClap(const ClapInstance& clap)
{
    clap.plugin->destroy(clap.plugin);
    clap.entry->deinit();
}

static bool embedClap(const char* const path, const uintptr_t parent)
{
    const ClapInstance clap = loadClap(path);

    clap_window_t window = {};
   #ifdef _WIN32
    window.api = CLAP_WINDOW_API_WIN32;
    window.win32 = reinterpret_cast<void*>(parent);
   #elif defined(__APPLE__)
    window.api = CLAP_WINDOW_API_COCOA;
    window.cocoa = reinterpret_cast<void*>(parent);
   #else
    window.api = CLAP_WINDOW_API_X11;
    window.x11 = parent;
   #endif

    if (! clap.gui->create(clap.plugin, window.api, false))
    {
        fprintf(stderr, "CLAP: %s offers no embedded %s UI\n", path, window.api);
        exit(2);
    }

    bool embedded = clap.gui->set_parent(clap.plugin, &window);
    if (embedded && sEditor != nullptr)
    {
        uint32_t width = 0, height = 0;
        embedded = clap.gui->get_size(clap.plugin, &width, &height) && resizeEditor(width, height)
                && clap.gui->show(clap.plugin);
        if (embedded)
        {
            sEditor->focusContent();
            clap.gui->hide(clap.plugin);
        }
    }

    clap.gui->destroy(clap.plugin);
    unloadClap(clap);
    return embedded;
}

// The CLAP build of a DGL_BACKEND=both plugin offers a floating window on Wayland besides X11. Wayland cannot
// embed, so it has to be offered floating only, and create() has to fail where there is no compositor to use,
// for a host to try X11 instead. Returns whether the window opened.
#ifdef __linux__
static bool floatClapOnWayland(const char* const path)
{
    const ClapInstance clap = loadClap(path);

    if (! clap.gui->is_api_supported(clap.plugin, CLAP_WINDOW_API_WAYLAND, true)
        || clap.gui->is_api_supported(clap.plugin, CLAP_WINDOW_API_WAYLAND, false)
        || clap.gui->create(clap.plugin, CLAP_WINDOW_API_WAYLAND, false))
    {
        fprintf(stderr, "CLAP: %s does not offer a Wayland window as floating only\n", path);
        exit(1);
    }

    bool opened = clap.gui->create(clap.plugin, CLAP_WINDOW_API_WAYLAND, true);

    if (opened)
    {
        uint32_t width = 0, height = 0;
        clap.gui->suggest_title(clap.plugin, "plugin-embed-host");
        opened = clap.gui->show(clap.plugin)
              && clap.gui->get_size(clap.plugin, &width, &height) && width != 0 && height != 0;
        clap.gui->hide(clap.plugin);
        clap.gui->destroy(clap.plugin);
    }

    unloadClap(clap);
    return opened;
}
#endif

// --------------------------------------------------------------------------------------------------------------------

// tests/edit-at-close: one edit ended while the editor was open, one that the UI ends as it is destroyed, one that it
// never ends, and one begun twice. The host makes the UI act each time it hears of an end while the editor closes:
// the UI ends that edit itself, and in one case makes another one, the second of the first parameter.
static int checkEdits(const int argc, char* argv[], const uintptr_t parent)
{
    if (argc != 3 || std::strncmp(argv[2], "vst3=", 5) != 0)
    {
        fprintf(stderr, "edits needs one vst3=PATH\n");
        return 2;
    }

    setUpVst3Host();
    sActWhileClosing = true;
    if (! embedVst3(argv[2] + 5, parent))
    {
        fprintf(stderr, "vst3 refused the native parent\n");
        return 1;
    }

    const int expectedBegins[] = { 2, 1, 1, 2 };
    int status = sEdits.size() == 4 ? 0 : 1;
    int number = 0;
    for (const auto& entry : sEdits)
    {
        const Edits& edits = entry.second;
        const bool ok = number < 4 && edits.begins == expectedBegins[number] && edits.ends == edits.begins;
        printf("plugin-embed-host: edit %d: %d begun, %d values, %d ended%s\n",
               number, edits.begins, edits.values, edits.ends, ok ? "" : ", which is wrong");
        if (! ok)
            status = 1;
        ++number;
    }
    if (number != 4)
        printf("plugin-embed-host: %d parameters were edited, not 4\n", number);
    return status;
}

// tests/plugin-editor-host builds examples/Parameters for this one.
static int checkSizes(const int argc, char* argv[], const uintptr_t parent)
{
    if (argc != 3 || std::strncmp(argv[2], "vst3=", 5) != 0)
    {
        fprintf(stderr, "sizes needs one vst3=PATH\n");
        return 2;
    }

    // Each case: the scale factor as the host asks for the size and as it attaches the view, which are two in a host
    // whose window is on another monitor than the main one; the one it tells in between, if any; the width it adds;
    // its answer to a request for another size.
    // Then the size it must get, the one it must be asked for (0 for none) and the editor's in the end, all of them
    // in units of the unscaled one, without the added width.
    static const struct {
        const char* name;
        const char* before;
        const char* attach;
        float told;
        int extraWidth;
        decltype(Sizing::answer) answer;
        double asked, resized, after;
    } cases[] = {
        { "unscaled",                               "1",   "1",   0.0f, 0,  Sizing::kResizes, 1.0, 0.0, 1.0 },
        { "scaled",                                 "1.5", "1.5", 0.0f, 0,  Sizing::kResizes, 1.5, 0.0, 1.5 },
        { "attached at another scale",              "1",   "1.5", 0.0f, 0,  Sizing::kResizes, 1.0, 1.5, 1.5 },
        { "attached at another scale, host fixed",  "1",   "1.5", 0.0f, 0,  Sizing::kRefuses, 1.0, 1.5, 1.0 },
        { "attached at another scale, resized by a host that says no",
                                                    "1",   "1.5", 0.0f, 0,  Sizing::kResizesAndRefuses, 1.0, 1.5, 1.5 },
        { "attached at another scale, host's size", "1",   "1.5", 0.0f, 40, Sizing::kResizes, 1.0, 0.0, 1.0 },
        { "told a scale after sizing the frame",    "1",   "1",   1.5f, 0,  Sizing::kResizes, 1.0, 1.5, 1.5 },
    };

    setUpVst3Host();
    int status = 0;
    int unscaledWidth = 0, unscaledHeight = 0;
    for (const auto& c : cases)
    {
        Sizing sizing = { c.before, c.attach, c.told, c.extraWidth, c.answer, {}, {}, {} };
        sSizing = &sizing;
        const bool embedded = embedVst3(argv[2] + 5, parent);
        sSizing = nullptr;

        const v3_view_rect& asked = sizing.asked;
        const v3_view_rect& resized = sizing.resized;
        const v3_view_rect& after = sizing.after;
        if (unscaledWidth == 0)
        {
            unscaledWidth = asked.right - asked.left;
            unscaledHeight = asked.bottom - asked.top;
        }
        const auto matches = [unscaledWidth, unscaledHeight](const v3_view_rect& rect, const double scale,
                                                             const int extraWidth) {
            return rect.right - rect.left == static_cast<int>(unscaledWidth * scale) + extraWidth
                && rect.bottom - rect.top == static_cast<int>(unscaledHeight * scale);
        };
        const bool ok = embedded && unscaledWidth > 0 && unscaledHeight > 0 && matches(asked, c.asked, 0)
                     && matches(resized, c.resized, 0) && matches(after, c.after, c.extraWidth);
        printf("plugin-embed-host: %s: told %dx%d, asked the host for %dx%d, ended at %dx%d%s\n", c.name,
               asked.right - asked.left, asked.bottom - asked.top,
               resized.right - resized.left, resized.bottom - resized.top,
               after.right - after.left, after.bottom - after.top, ok ? "" : ", which is wrong");
        if (! ok)
            status = 1;
    }
    return status;
}

static int checkPlugins(const int argc, char* argv[], const uintptr_t parent, const bool expectEmbedded)
{
    setUpVst3Host();

    int status = 0;
    for (int i = 2; i < argc; ++i)
    {
        const char* const format = argv[i];
        const char* const path = std::strchr(format, '=');
        if (path == nullptr)
        {
            fprintf(stderr, "'%s' is not FORMAT=PATH\n", format);
            return 2;
        }

       #ifdef __linux__
        if (std::strncmp(format, "clap-wayland=", 13) == 0)
        {
            const bool expectOpened = std::getenv("WAYLAND_DISPLAY") != nullptr;
            const bool opened = floatClapOnWayland(path + 1);
            const bool ok = opened == expectOpened;
            printf("plugin-embed-host: clap %s a floating Wayland window%s\n",
                   opened ? "opened" : "did not open",
                   ok ? "" : opened ? ", which it should not have" : ", which it should have");
            if (! ok)
                status = 1;
            continue;
        }
       #endif

        bool embedded;
       #ifdef __linux__
        if (std::strncmp(format, "vst2=", 5) == 0)
            embedded = embedVst2(path + 1, parent);
        else
       #endif
        if (std::strncmp(format, "vst3=", 5) == 0)
            embedded = embedVst3(path + 1, parent);
        else if (std::strncmp(format, "clap=", 5) == 0)
            embedded = embedClap(path + 1, parent);
        else
        {
            fprintf(stderr, "unknown format in '%s'\n", format);
            return 2;
        }

        const bool ok = embedded == expectEmbedded;
        printf("plugin-embed-host: %.4s %s the native parent%s\n",
               format, embedded ? "embedded in" : "refused", ok ? "" : ", which it should not have");
        if (! ok)
            status = 1;
    }

    return status;
}

struct HostWindows {
    std::unique_ptr<Application> mainApp;
    std::unique_ptr<Application> editorApp;
    std::unique_ptr<Window> mainWindow;
    std::unique_ptr<ExternalEditorWindow> editor;

    ~HostWindows()
    {
        sEditor = nullptr;
        if (editor)
            editor->close();
        if (mainWindow)
            mainWindow->close();
    }
};

int main(const int argc, char* argv[])
{
   #ifdef __linux__
    const bool mixed = argc > 1 && std::strcmp(argv[1], "mixed") == 0;
    const bool refused = argc > 1 && std::strcmp(argv[1], "refused") == 0;
   #else
    const bool mixed = false;
    const bool refused = false;
   #endif
    const bool embedded = argc > 1 && std::strcmp(argv[1], "embedded") == 0;
    const bool edits = argc > 1 && std::strcmp(argv[1], "edits") == 0;
    const bool sizes = argc > 1 && std::strcmp(argv[1], "sizes") == 0;
    if (argc < 3 || (!embedded && !edits && !sizes && !mixed && !refused))
    {
        std::fprintf(stderr, "usage: %s embedded [vst3=PATH] [clap=PATH]\n       %s edits vst3=PATH\n"
                             "       %s sizes vst3=PATH\n", argv[0], argv[0], argv[0]);
       #ifdef __linux__
        std::fprintf(stderr, "Linux also supports mixed, refused, vst2=PATH, and clap-wayland=PATH.\n");
       #endif
        return 2;
    }

    if (refused)
        return checkPlugins(argc, argv, 0x2a00001, false);

    HostWindows host;
   #ifdef __linux__
    const auto mainSystem = mixed ? Application::kWindowSystemWayland : Application::kWindowSystemX11;
   #else
    const auto mainSystem = Application::kWindowSystemAuto;
   #endif
    host.mainApp.reset(new Application(true, Application::kTypeAuto, mainSystem));
    if (host.mainApp->getWindowSystem() != mainSystem)
    {
        std::fprintf(stderr, "could not open the main window's required backend\n");
        return 2;
    }
    if (mixed)
    {
        host.editorApp.reset(new Application(true, Application::kTypeAuto, Application::kWindowSystemX11));
        if (host.editorApp->getWindowSystem() != Application::kWindowSystemX11)
        {
            std::fprintf(stderr, "could not open the X11 editor backend\n");
            return 2;
        }
    }
    Application& editorApp = host.editorApp ? *host.editorApp : *host.mainApp;

    host.mainWindow.reset(new Window(*host.mainApp));
    host.mainWindow->setSize(480, 360);
    host.mainWindow->show();
    host.editor.reset(new ExternalEditorWindow(editorApp, host.mainWindow.get()));
    host.editor->setResizable(true);
    host.editor->setGeometryConstraints(16, 16);
    host.editor->setMaximumSize(4096, 4096);
    host.editor->setSize(640, 480);
    host.editor->show();
    host.mainApp->idle();

    sEditor = host.editor.get();
    const uintptr_t parent = sEditor->getNativeWindowHandle();
    if (!host.mainWindow->getNativeWindowHandle() || !parent || !sEditor->isVisible() ||
        sEditor->requestContentSize(8192, 8192) || !sEditor->requestContentSize(640, 480))
    {
        std::fprintf(stderr, "could not create or size the native editor container\n");
        return 2;
    }

    if (edits)
        return checkEdits(argc, argv, parent);

    if (sizes)
        return checkSizes(argc, argv, parent);

    if (!mixed)
        return checkPlugins(argc, argv, parent, true);

    int status = 2;
    if (!editorApp.post([&] {
        status = checkPlugins(argc, argv, parent, true);
        host.mainApp->quit();
    }))
        return 2;
    host.mainApp->exec();
    return status;
}
