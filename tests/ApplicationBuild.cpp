// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

// An application made with daf_add_application() and daf_embed_files() that looks at itself: at what the system
// knows about it, at its icon, its files and its helper. tests/application/CMakeLists.txt has what it is made of.

#undef NDEBUG

#include "Files.hpp"
#include "WindowIconChecks.hpp"

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(__APPLE__)
# include <ImageIO/ImageIO.h>
# include <Security/Security.h>
# include <mach-o/dyld.h>
# include <climits>
#elif !defined(_WIN32)
# include <climits>
# include <unistd.h>
#endif

#ifndef _WIN32
# include <sys/wait.h>
#endif

#if defined(__APPLE__) || defined(_WIN32)
// The two characters beyond ASCII, é and ©, are written as UTF-8 here, whatever the compiler takes this file for.
static const char kProductName[] = "T\xC3\xA9st \"App\" & <Co>; ${1} a@b@c";
static const char kCopyright[] = "\xC2\xA9 2026 Dusk Audio;\nall of it";
#endif

struct Colour {
    int red, green, blue, alpha;
};

// Whether a picture is the icon, which has a red, a green, a blue and a half transparent yellow quarter, going by the
// middle of each
template <class ColourAt>
static bool isIcon(const unsigned size, const int distance, const ColourAt& colourAt)
{
    const Colour quarters[] = { { 230, 40, 30, 255 }, { 20, 180, 60, 255 }, { 30, 70, 220, 255 }, { 250, 240, 10, 128 } };
    for (unsigned i = 0; i < 4; ++i)
    {
        const Colour found = colourAt((i % 2 * 2 + 1) * size / 4, (i / 2 * 2 + 1) * size / 4);
        const Colour& wanted = quarters[i];
        if (std::abs(found.red - wanted.red) > distance || std::abs(found.green - wanted.green) > distance
            || std::abs(found.blue - wanted.blue) > distance || std::abs(found.alpha - wanted.alpha) > distance)
            return false;
    }
    return true;
}

static std::string readFile(const std::string& path)
{
    std::string content;
   #ifdef _WIN32
    wchar_t widePath[1024] = {};
    assert(MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, widePath, 1024) != 0);
    std::FILE* const file = _wfopen(widePath, L"rb");
   #else
    std::FILE* const file = std::fopen(path.c_str(), "rb");
   #endif
    assert(file != nullptr);
    char buffer[4096];
    while (const size_t count = std::fread(buffer, 1, sizeof(buffer), file))
        content.append(buffer, count);
    std::fclose(file);
    return content;
}

static void checkFiles()
{
    assert(sizeof(Files::files) / sizeof(Files::files[0]) == 15);
    for (const Files::File* const file : Files::files)
    {
        const std::string content = readFile(std::string(TEST_FILES_DIR "/") + file->name);
        assert(file->size == content.size() && std::memcmp(file->data, content.data(), file->size) == 0);
        assert(file->data[file->size] == 0 && reinterpret_cast<uintptr_t>(file->data) % 8 == 0);
        assert(Files::find(file->name) == file);
    }
    assert(Files::files[0] == &Files::icon_png && Files::icon_png.size > 100);
    assert(Files::_9_bytes_bin.size == 9 && Files::empty.size == 0 && Files::a_file___txt.size != 0);
    assert(Files::find("gr\xC3\xB6\xC3\x9F" "e") != nullptr); // größe
    assert(Files::find("icon") == nullptr && Files::find("") == nullptr);
}

static std::string ownPath()
{
   #if defined(_WIN32)
    char path[MAX_PATH] = {};
    assert(GetModuleFileNameA(nullptr, path, MAX_PATH) < MAX_PATH);
    return path;
   #elif defined(__APPLE__)
    char path[PATH_MAX], full[PATH_MAX];
    uint32_t size = sizeof(path);
    assert(_NSGetExecutablePath(path, &size) == 0 && realpath(path, full) != nullptr);
    return full;
   #else
    char path[PATH_MAX] = {};
    assert(readlink("/proc/self/exe", path, sizeof(path) - 1) > 0);
    return path;
   #endif
}

static std::string helperPath()
{
    const std::string path = ownPath();
    return path.substr(0, path.find_last_of("/\\") + 1) + "application-helper" + (path.substr(path.size() - 4) == ".exe" ? ".exe" : "");
}

static void checkHelper()
{
   #ifdef _WIN32
    assert(std::system(("\"" + helperPath() + "\"").c_str()) == 7);
   #else
    const int status = std::system(("'" + helperPath() + "'").c_str());
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 7);
   #endif
}

#if defined(__APPLE__)
static std::string toText(const CFTypeRef value)
{
    char text[1024] = {};
    assert(value != nullptr && CFGetTypeID(value) == CFStringGetTypeID());
    assert(CFStringGetCString(static_cast<CFStringRef>(value), text, sizeof(text), kCFStringEncodingUTF8));
    return text;
}

static std::string entry(const char* const key)
{
    const CFStringRef name = CFStringCreateWithCString(nullptr, key, kCFStringEncodingUTF8);
    const std::string text = toText(CFBundleGetValueForInfoDictionaryKey(CFBundleGetMainBundle(), name));
    CFRelease(name);
    return text;
}

static void checkProperties()
{
    assert(entry("CFBundleIdentifier") == "com.dusk-audio.application-test");
    assert(entry("CFBundleName") == kProductName && entry("CFBundleDisplayName") == kProductName);
    assert(entry("CFBundleShortVersionString") == "1.20.3" && entry("CFBundleVersion") == "1.20.3");
    assert(entry("NSHumanReadableCopyright") == kCopyright && entry("CFBundlePackageType") == "APPL");
    assert(entry("LSMinimumSystemVersion") == TEST_MINIMUM_SYSTEM);
    assert(entry("NSMicrophoneUsageDescription") == "Records you; <really> = yes");
    assert(ownPath().substr(ownPath().find_last_of('/') + 1) == entry("CFBundleExecutable"));

    const CFTypeRef types = CFBundleGetValueForInfoDictionaryKey(CFBundleGetMainBundle(), CFSTR("CFBundleDocumentTypes"));
    assert(types != nullptr && CFArrayGetCount(static_cast<CFArrayRef>(types)) == 2);
    const std::vector<std::string> expected[] = { { "Test & Session", "daftest", "daftest2" }, { "Sound", "wav" } };
    for (int i = 0; i < 2; ++i)
    {
        const CFDictionaryRef type = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(static_cast<CFArrayRef>(types), i));
        const CFArrayRef extensions = static_cast<CFArrayRef>(CFDictionaryGetValue(type, CFSTR("CFBundleTypeExtensions")));
        std::vector<std::string> found = { toText(CFDictionaryGetValue(type, CFSTR("CFBundleTypeName"))) };
        for (CFIndex j = 0; j < CFArrayGetCount(extensions); ++j)
            found.push_back(toText(CFArrayGetValueAtIndex(extensions, j)));
        assert(found == expected[i]);
    }
}

static void checkIcon()
{
    const CFStringRef name = CFStringCreateWithCString(nullptr, entry("CFBundleIconFile").c_str(), kCFStringEncodingUTF8);
    const CFURLRef url = CFBundleCopyResourceURL(CFBundleGetMainBundle(), name, nullptr, nullptr);
    assert(url != nullptr);
    const CGImageSourceRef source = CGImageSourceCreateWithURL(url, nullptr);
    assert(source != nullptr);

    std::vector<size_t> sizes;
    const CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    for (size_t i = 0; i < CGImageSourceGetCount(source); ++i)
    {
        const CGImageRef image = CGImageSourceCreateImageAtIndex(source, i, nullptr);
        const size_t size = CGImageGetWidth(image);
        assert(CGImageGetHeight(image) == size);
        std::vector<unsigned char> pixels(size * size * 4);
        const CGContextRef context = CGBitmapContextCreate(pixels.data(), size, size, 8, size * 4, space,
                                                           static_cast<uint32_t>(kCGImageAlphaPremultipliedLast));
        CGContextDrawImage(context, CGRectMake(0, 0, size, size), image);
        assert(isIcon(static_cast<unsigned>(size), 12, [&](const unsigned x, const unsigned y) -> Colour {
            const unsigned char* const pixel = &pixels[(y * size + x) * 4];
            const int alpha = std::max<int>(pixel[3], 1);
            return { pixel[0] * 255 / alpha, pixel[1] * 255 / alpha, pixel[2] * 255 / alpha, pixel[3] };
        }));
        CGContextRelease(context);
        CGImageRelease(image);
        sizes.push_back(size);
    }
    for (const size_t size : { 16, 32, 64, 128, 256 })
        assert(std::count(sizes.begin(), sizes.end(), size) != 0);

    CGColorSpaceRelease(space);
    CFRelease(source);
    CFRelease(url);
    CFRelease(name);
}

static void checkSignature(const std::string& path)
{
    const CFURLRef url = CFURLCreateFromFileSystemRepresentation(nullptr, reinterpret_cast<const UInt8*>(path.data()),
                                                                 static_cast<CFIndex>(path.size()), false);
    SecStaticCodeRef code = nullptr;
    assert(SecStaticCodeCreateWithPath(url, kSecCSDefaultFlags, &code) == errSecSuccess);
    assert(SecStaticCodeCheckValidity(code, kSecCSCheckAllArchitectures | kSecCSCheckNestedCode | kSecCSStrictValidate,
                                      nullptr) == errSecSuccess);

    CFDictionaryRef information = nullptr;
    assert(SecCodeCopySigningInformation(code, kSecCSSigningInformation, &information) == errSecSuccess);
    uint32_t flags = 0;
    const CFTypeRef number = CFDictionaryGetValue(information, kSecCodeInfoFlags);
    assert(number != nullptr && CFNumberGetValue(static_cast<CFNumberRef>(number), kCFNumberSInt32Type, &flags));
    assert((flags & kSecCodeSignatureRuntime) != 0);

    const CFTypeRef entitlements = CFDictionaryGetValue(information, kSecCodeInfoEntitlementsDict);
    assert(entitlements != nullptr && CFDictionaryGetCount(static_cast<CFDictionaryRef>(entitlements)) == 2);
    for (const CFStringRef key : { CFSTR("com.apple.security.device.audio-input"),
                                   CFSTR("com.apple.security.cs.disable-library-validation") })
        assert(CFDictionaryGetValue(static_cast<CFDictionaryRef>(entitlements), key) == kCFBooleanTrue);

    CFRelease(information);
    CFRelease(code);
    CFRelease(url);
}

static void checkApplication()
{
    checkProperties();
    checkIcon();

    const std::string path = ownPath();
    checkSignature(path.substr(0, path.rfind("/Contents/MacOS/")));
    checkSignature(helperPath());
}
#elif defined(_WIN32) || defined(HAVE_X11)
// The windows of the application have its icon.
static void checkWindowIcon(const std::vector<unsigned>& sizes)
{
    WindowIconChecks::Application app(true);
   #ifndef _WIN32
    // Wayland does not tell which icon a window has.
    if (app.getWindowSystem() != WindowIconChecks::Application::kWindowSystemX11)
        return;
   #endif
    WindowIconChecks::IconWindow window(app);
    std::vector<unsigned> found;
    for (int attempt = 0; attempt < 100 && found.size() != sizes.size(); ++attempt)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        found.clear();
        for (const WindowIconChecks::Found& icon : WindowIconChecks::read(window))
        {
            assert(icon.width == icon.height);
            assert(isIcon(icon.width, 2, [&](const unsigned x, const unsigned y) -> Colour {
                const uint32_t pixel = icon.pixels[y * icon.width + x];
                return { static_cast<int>(pixel >> 16 & 255), static_cast<int>(pixel >> 8 & 255),
                         static_cast<int>(pixel & 255), static_cast<int>(pixel >> 24) };
            }));
            found.push_back(icon.width);
        }
    }
    assert(found == sizes);
}

#ifdef _WIN32
static std::string toUTF8(const wchar_t* const text)
{
    char result[1024] = {};
    assert(WideCharToMultiByte(CP_UTF8, 0, text, -1, result, sizeof(result), nullptr, nullptr) != 0);
    return result;
}

static std::vector<char> versionResource()
{
    WCHAR path[MAX_PATH] = {};
    assert(GetModuleFileNameW(nullptr, path, MAX_PATH) < MAX_PATH);
    std::vector<char> resource(GetFileVersionInfoSizeW(path, nullptr));
    assert(!resource.empty() && GetFileVersionInfoW(path, 0, static_cast<DWORD>(resource.size()), resource.data()));
    return resource;
}

static void checkVersion()
{
    const std::vector<char> resource = versionResource();
    void* value = nullptr;
    UINT length = 0;
    assert(VerQueryValueW(resource.data(), L"\\", &value, &length));
    const VS_FIXEDFILEINFO& fixed = *static_cast<const VS_FIXEDFILEINFO*>(value);
    assert(fixed.dwFileVersionMS == MAKELONG(20, 1) && fixed.dwFileVersionLS == MAKELONG(0, 3));
    assert(fixed.dwProductVersionMS == MAKELONG(20, 1) && fixed.dwProductVersionLS == MAKELONG(0, 3));
    assert(fixed.dwFileType == VFT_APP);

    const std::pair<const wchar_t*, std::string> texts[] = {
        { L"CompanyName", "Dusk \\new \"Audio\"" }, { L"FileDescription", kProductName }, { L"FileVersion", "1.20.3" },
        { L"InternalName", "application-test" }, { L"LegalCopyright", kCopyright },
        { L"OriginalFilename", "application-test.exe" }, { L"ProductName", kProductName },
        { L"ProductVersion", "1.20.3" } };
    for (const auto& text : texts)
    {
        assert(VerQueryValueW(resource.data(), (std::wstring(L"\\StringFileInfo\\040904b0\\") + text.first).c_str(),
                              &value, &length));
        const std::string found = toUTF8(static_cast<const wchar_t*>(value));
        if (found != text.second)
            std::fprintf(stderr, "%ls is \"%s\" instead of \"%s\"\n", text.first, found.c_str(), text.second.c_str());
        assert(found == text.second);
    }
}

// The sizes of icon number 1, which is the first in the program and so the one that the Explorer shows
static std::vector<unsigned> iconSizes()
{
    const HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(14)); // RT_GROUP_ICON
    assert(resource != nullptr);
    const unsigned char* const group = static_cast<const unsigned char*>(LockResource(LoadResource(nullptr, resource)));
    std::vector<unsigned> sizes;
    for (int i = 0; i < group[4]; ++i)
        sizes.push_back(group[6 + 14 * i] != 0 ? group[6 + 14 * i] : 256);
    return sizes;
}

static void checkApplication()
{
    // before DGL could have changed it
    assert(AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(), DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2));

    const HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(24)); // RT_MANIFEST
    assert(resource != nullptr);
    const std::string manifest(static_cast<const char*>(LockResource(LoadResource(nullptr, resource))),
                               SizeofResource(nullptr, resource));
    for (const char* const part : { "Microsoft.Windows.Common-Controls", "asInvoker", "com.dusk-audio.application-test" })
        assert(manifest.find(part) != std::string::npos);

    const char* const image = reinterpret_cast<const char*>(GetModuleHandleW(nullptr));
    const LONG header = reinterpret_cast<const IMAGE_DOS_HEADER*>(image)->e_lfanew;
    assert(reinterpret_cast<const IMAGE_NT_HEADERS*>(image + header)->OptionalHeader.Subsystem == IMAGE_SUBSYSTEM_WINDOWS_GUI);

    checkVersion();
    assert((iconSizes() == std::vector<unsigned>{ 16, 20, 24, 32, 40, 48, 64, 128, 256 }));

    const auto sizeFor = [](const double points) {
        const double wanted = points * GetDpiForSystem() / 96.0;
        for (const unsigned size : iconSizes())
            if (size >= wanted)
                return static_cast<unsigned>(wanted + 0.5);
        return 256u;
    };
    checkWindowIcon({ sizeFor(16), sizeFor(32) });
}
#else
static void checkApplication()
{
    checkWindowIcon({ 16, 24, 32, 48, 64, 128 });
}
#endif
#else
static void checkApplication() {}
#endif

int main()
{
   #ifdef _WIN32
    // there is no console to read a failed assertion from
    _set_error_mode(_OUT_TO_STDERR);
   #endif
    checkApplication();
    checkFiles();
    checkHelper();
    return 0;
}
