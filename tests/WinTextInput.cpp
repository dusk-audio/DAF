// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#undef NDEBUG

#include <winsock2.h>
#include <windows.h>
#include <imm.h>

#include <cassert>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

// Exercise real HWND messages with a controlled IMM data source. This also runs
// with the default English keyboard and on a noninteractive test desktop.
static struct ImeFixture {
    std::wstring preedit;
    std::wstring result;
    LONG cursor = -1;
    COMPOSITIONFORM composition = {};
    CANDIDATEFORM candidate = {};
    unsigned contextAccesses = 0;
    unsigned contextReleases = 0;
    unsigned cancellations = 0;
} ime;

static HWND focusedWindow = nullptr;

static HWND WINAPI testGetFocus()
{
    return focusedWindow;
}

static HIMC WINAPI testImeContext(HWND)
{
    ++ime.contextAccesses;
    return reinterpret_cast<HIMC>(&ime);
}

static BOOL WINAPI testReleaseImeContext(HWND, HIMC)
{
    ++ime.contextReleases;
    return TRUE;
}

static LONG WINAPI testImeString(HIMC, DWORD kind, LPVOID buffer, DWORD size)
{
    if (kind == GCS_CURSORPOS)
        return ime.cursor;

    const std::wstring* const value = kind == GCS_COMPSTR ? &ime.preedit
                                   : kind == GCS_RESULTSTR ? &ime.result : nullptr;
    if (value == nullptr)
        return IMM_ERROR_NODATA;

    const DWORD bytes = static_cast<DWORD>(value->size() * sizeof(wchar_t));
    if (buffer != nullptr)
    {
        assert(bytes <= size);
        std::memcpy(buffer, value->data(), bytes);
    }
    return static_cast<LONG>(bytes);
}

static BOOL WINAPI testImeCompositionPosition(HIMC, LPCOMPOSITIONFORM form)
{
    ime.composition = *form;
    return TRUE;
}

static BOOL WINAPI testImeCandidatePosition(HIMC, LPCANDIDATEFORM form)
{
    ime.candidate = *form;
    return TRUE;
}

static BOOL WINAPI testImeNotify(HIMC, DWORD action, DWORD data, DWORD)
{
    assert(action == NI_COMPOSITIONSTR && data == CPS_CANCEL);
    ++ime.cancellations;
    return TRUE;
}

#define GetFocus testGetFocus
#define ImmGetContext testImeContext
#define ImmReleaseContext testReleaseImeContext
#define ImmGetCompositionStringW testImeString
#define ImmSetCompositionWindow testImeCompositionPosition
#define ImmSetCandidateWindow testImeCandidatePosition
#define ImmNotifyIME testImeNotify
#include "dgl/src/pugl.cpp"
#undef GetFocus
#undef ImmGetContext
#undef ImmReleaseContext
#undef ImmGetCompositionStringW
#undef ImmSetCompositionWindow
#undef ImmSetCandidateWindow
#undef ImmNotifyIME

using namespace DGL_NAMESPACE;

struct InputEvent {
    PuglEventType type;
    std::string text;
    int32_t cursorBegin;
    int32_t cursorEnd;
    uint32_t character;
};

static std::string keys; // P is a press, r a repeated one and R a release
static bool usesKeys = true;
static std::function<void()> whenLoopEnds;
static HWND activatedByKey = nullptr; // The window that a press makes the active one, if any

static PuglStatus onEvent(PuglView* view, const PuglEvent* event)
{
    auto& events = *static_cast<std::vector<InputEvent>*>(puglGetHandle(view));
    if (event->type == PUGL_TEXT_PREEDIT || event->type == PUGL_TEXT_COMMIT)
    {
        const auto& text = event->textInput;
        events.push_back({event->type, text.utf8, text.cursorBegin, text.cursorEnd, 0});
    }
    else if (event->type == PUGL_TEXT)
        events.push_back({event->type, event->text.string, -1, -1, event->text.character});
    else if (event->type == PUGL_KEY_PRESS || event->type == PUGL_KEY_RELEASE)
    {
        keys += event->type == PUGL_KEY_RELEASE ? 'R' : (event->key.flags & PUGL_IS_REPEAT) != 0 ? 'r' : 'P';
        if (event->type == PUGL_KEY_PRESS && activatedByKey)
            SetActiveWindow(activatedByKey);
        return usesKeys ? PUGL_SUCCESS : PUGL_UNSUPPORTED;
    }
    else if (event->type == PUGL_LOOP_LEAVE && whenLoopEnds)
        whenLoopEnds();
    return PUGL_SUCCESS;
}

static void sendKey(const HWND hwnd, const UINT message, const LPARAM state, const UINT key = 'B')
{
    SendMessageW(hwnd, message, key, 1 | (MapVirtualKeyW(key, MAPVK_VK_TO_VSC) << 16) | (state << 30));
}

static std::string holdKey(const HWND hwnd, const UINT down, const UINT up)
{
    keys.clear();
    sendKey(hwnd, down, 0);
    sendKey(hwnd, down, 1);
    sendKey(hwnd, up, 3);
    return keys;
}

static std::string hostKeys; // The same for what an embedded view leaves to its host.

static LRESULT CALLBACK recordHostKey(const HWND hwnd, const UINT message, const WPARAM wParam, const LPARAM lParam)
{
    if (message == WM_KEYDOWN || message == WM_SYSKEYDOWN)
        hostKeys += (lParam & (LPARAM(1) << 30)) != 0 ? 'r' : 'P';
    else if (message == WM_KEYUP || message == WM_SYSKEYUP)
        hostKeys += 'R';
    else
        return DefWindowProcW(hwnd, message, wParam, lParam);
    return 0;
}

static void checkEmbeddedKeys(PuglWorld* const world, void* const handle)
{
    const HWND host = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0, 320, 240, nullptr, nullptr, nullptr, nullptr);
    assert(host);
    SetWindowLongPtrW(host, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(recordHostKey));
    PuglView* const view = puglNewView(world);
    assert(view);
    puglSetHandle(view, handle);
    assert(puglSetBackend(view, puglStubBackend()) == PUGL_SUCCESS);
    assert(puglSetEventFunc(view, onEvent) == PUGL_SUCCESS);
    assert(puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 320, 240) == PUGL_SUCCESS);
    assert(puglSetParent(view, reinterpret_cast<PuglNativeView>(host)) == PUGL_SUCCESS);
    assert(puglRealize(view) == PUGL_SUCCESS);
    const HWND hwnd = reinterpret_cast<HWND>(puglGetNativeView(view));

    const auto hold = [hwnd](const UINT down, const UINT up) {
        hostKeys.clear();
        const std::string viewKeys = holdKey(hwnd, down, up);
        return viewKeys + ' ' + hostKeys;
    };
    for (const bool alt : {false, true})
    {
        const UINT down = alt ? WM_SYSKEYDOWN : WM_KEYDOWN;
        const UINT up = alt ? WM_SYSKEYUP : WM_KEYUP;
        usesKeys = false;
        assert(puglSetViewHint(view, PUGL_IGNORE_KEY_REPEAT, PUGL_FALSE) == PUGL_SUCCESS);
        assert(hold(down, up) == "PrR PrR");
        // A view that does without the repeats still leaves them to the host with the key.
        assert(puglSetViewHint(view, PUGL_IGNORE_KEY_REPEAT, PUGL_TRUE) == PUGL_SUCCESS);
        assert(hold(down, up) == "PR PrR");
        // It is up to each key, whichever one goes down in the meantime.
        hostKeys.clear();
        sendKey(hwnd, down, 0);
        usesKeys = true;
        sendKey(hwnd, down, 0, 'C');
        sendKey(hwnd, down, 1);
        sendKey(hwnd, down, 1, 'C');
        assert(hostKeys == "Pr");
        usesKeys = false;
        sendKey(hwnd, up, 3);
        sendKey(hwnd, down, 1);
        assert(hostKeys == "PrR");
        // The next press goes to another window, and the view gets the focus while the key is still down.
        sendKey(hwnd, down, 0);
        SendMessageW(hwnd, WM_KILLFOCUS, 0, 0);
        SendMessageW(hwnd, WM_SETFOCUS, 0, 0);
        hostKeys.clear();
        sendKey(hwnd, down, 1);
        assert(hostKeys.empty());
        usesKeys = true;
        assert(hold(down, up) == "PR ");
    }

    puglFreeView(view);
    DestroyWindow(host);
}

static WNDPROC viewProc = nullptr;
static std::vector<WPARAM> commands;

static LRESULT CALLBACK recordCommand(const HWND hwnd, const UINT message, const WPARAM wParam, const LPARAM lParam)
{
    if (message != WM_SYSCOMMAND)
        return CallWindowProcW(viewProc, hwnd, message, wParam, lParam);
    commands.push_back(wParam & 0xFFF0);
    return 0;
}

static LRESULT CALLBACK recordOtherCommand(const HWND hwnd, const UINT message, const WPARAM wParam, const LPARAM lParam)
{
    if (message != WM_SYSCOMMAND)
        return DefWindowProcW(hwnd, message, wParam, lParam);
    commands.push_back(wParam & 0xFFF0);
    return 0;
}

// Return what Windows does with a key and Alt after the view has had them. A window that is active but does not have
// the focus gets every key like this, also without Alt.
static std::vector<WPARAM> pressWithAlt(const HWND hwnd, const UINT key, const WPARAM character, const bool alt = true)
{
    const LPARAM lParam = 1 | (MapVirtualKeyW(key, MAPVK_VK_TO_VSC) << 16) | (LPARAM(alt) << 29);
    commands.clear();
    SendMessageW(hwnd, WM_SYSKEYDOWN, key, lParam);
    if (character != 0)
        SendMessageW(hwnd, WM_SYSCHAR, character, lParam);
    SendMessageW(hwnd, WM_SYSKEYUP, key, lParam | (LPARAM(3) << 30));
    MSG message;
    for (const HWND window : {hwnd, activatedByKey})
        while (window && PeekMessageW(&message, window, 0, 0, PM_REMOVE))
            DispatchMessageW(&message);
    return commands;
}

int main()
{
    std::vector<InputEvent> events;
    PuglWorld* const world = puglNewWorld(PUGL_PROGRAM, 0);
    assert(world);
    PuglView* const view = puglNewView(world);
    assert(view);
    puglSetHandle(view, &events);
    assert(puglSetBackend(view, puglStubBackend()) == PUGL_SUCCESS);
    assert(puglSetEventFunc(view, onEvent) == PUGL_SUCCESS);
    assert(puglSetSizeHint(view, PUGL_DEFAULT_SIZE, 320, 240) == PUGL_SUCCESS);
    assert(puglSetViewString(view, PUGL_WINDOW_TITLE, "DAF \xE6\x97\xA5") == PUGL_SUCCESS);
    assert(puglRealize(view) == PUGL_SUCCESS);
    const HWND hwnd = reinterpret_cast<HWND>(puglGetNativeView(view));
    wchar_t title[16] = {};
    assert(IsWindowUnicode(hwnd));
    assert(GetWindowTextW(hwnd, title, 16) == 5 && std::wstring(title) == L"DAF \u65E5");

    SendMessageW(hwnd, WM_CHAR, L'a', 0);
    assert(events.size() == 1 && events.back().type == PUGL_TEXT && events.back().text == "a");

    focusedWindow = hwnd;
    puglSetTextInput(view, true, PuglRect{40, 50, 2, 18});
    assert(ime.composition.dwStyle == CFS_POINT && ime.composition.ptCurrentPos.x == 40
           && ime.composition.ptCurrentPos.y == 50);
    assert(ime.candidate.dwStyle == CFS_EXCLUDE && ime.candidate.ptCurrentPos.x == 40
           && ime.candidate.ptCurrentPos.y == 68 && ime.candidate.rcArea.right == 42
           && ime.candidate.rcArea.bottom == 68);
    SendMessageW(hwnd, WM_IME_STARTCOMPOSITION, 0, 0);
    puglSetTextInput(view, true, PuglRect{60, 75, 3, 21});
    assert(ime.candidate.ptCurrentPos.x == 60 && ime.candidate.ptCurrentPos.y == 96
           && ime.candidate.rcArea.right == 63 && ime.candidate.rcArea.bottom == 96);

    ime.preedit = {L'A', 0x65E5, 0xD83D, 0xDE00, 0x672C};
    ime.cursor = 3; // Between the surrogate units. Report the preceding UTF-8 boundary.
    SendMessageW(hwnd, WM_IME_COMPOSITION, 0, GCS_COMPSTR | GCS_CURSORPOS);
    assert(events.size() == 2 && events.back().type == PUGL_TEXT_PREEDIT);
    assert(events.back().text == "A\xE6\x97\xA5\xF0\x9F\x98\x80\xE6\x9C\xAC");
    assert(events.back().cursorBegin == 4 && events.back().cursorEnd == 4);
    ime.cursor = 4;
    SendMessageW(hwnd, WM_IME_COMPOSITION, 0, GCS_CURSORPOS);
    assert(events.size() == 3 && events.back().cursorBegin == 8 && events.back().cursorEnd == 8);

    ime.result = {0x65E5, 0x672C};
    SendMessageW(hwnd, WM_IME_COMPOSITION, 0, GCS_RESULTSTR);
    assert(events.size() == 5 && events[3].type == PUGL_TEXT_COMMIT);
    assert(events[3].text == "\xE6\x97\xA5\xE6\x9C\xAC" && events[3].cursorBegin == -1);
    assert(events.back().type == PUGL_TEXT_PREEDIT && events.back().text.empty());
    SendMessageW(hwnd, WM_IME_CHAR, 0x65E5, 0);
    SendMessageW(hwnd, WM_IME_ENDCOMPOSITION, 0, 0);
    assert(events.size() == 5);

    assert(PostMessageW(hwnd, WM_CHAR, 0xD83D, 0));
    assert(PostMessageW(hwnd, WM_CHAR, 0xDE00, 0));
    assert(puglUpdate(world, 0) == PUGL_SUCCESS);
    assert(events.size() == 6 && events.back().type == PUGL_TEXT);
    assert(events.back().text == "\xF0\x9F\x98\x80" && events.back().character == 0x1F600);

    SendMessageW(hwnd, WM_IME_STARTCOMPOSITION, 0, 0);
    SendMessageW(hwnd, WM_IME_COMPOSITION, 0, GCS_COMPSTR);
    SendMessageW(hwnd, WM_IME_COMPOSITION, 0, 0);
    SendMessageW(hwnd, WM_IME_ENDCOMPOSITION, 0, 0);
    assert(events.size() == 8 && events.back().type == PUGL_TEXT_PREEDIT && events.back().text.empty());

    SendMessageW(hwnd, WM_IME_STARTCOMPOSITION, 0, 0);
    SendMessageW(hwnd, WM_IME_COMPOSITION, 0, GCS_COMPSTR);
    puglSetTextInput(view, false, PuglRect{});
    assert(ime.cancellations == 1);
    SendMessageW(hwnd, WM_IME_ENDCOMPOSITION, 0, 0);
    assert(events.size() == 9 && !events.back().text.empty());
    SendMessageW(hwnd, WM_CHAR, L'b', 0);
    assert(events.size() == 10 && events.back().type == PUGL_TEXT && events.back().text == "b");

    puglSetTextInput(view, true, PuglRect{});
    SendMessageW(hwnd, WM_IME_STARTCOMPOSITION, 0, 0);
    SendMessageW(hwnd, WM_IME_COMPOSITION, 0, GCS_COMPSTR);
    focusedWindow = nullptr;
    SendMessageW(hwnd, WM_KILLFOCUS, 0, 0);
    SendMessageW(hwnd, WM_IME_ENDCOMPOSITION, 0, 0);
    assert(events.size() == 12 && events.back().type == PUGL_TEXT_PREEDIT && events.back().text.empty());

    SendMessageW(hwnd, WM_IME_STARTCOMPOSITION, 0, 0);
    ime.preedit = {L'A', 0xD83D, 0xDE00, L'B'};
    ime.cursor = 3;
    SendMessageW(hwnd, WM_IME_COMPOSITION, 0, GCS_COMPSTR | GCS_CURSORPOS);
    SendMessageW(hwnd, WM_IME_COMPOSITION, 0x65E5, CS_INSERTCHAR | CS_NOMOVECARET);
    assert(events.size() == 14 && events.back().type == PUGL_TEXT_PREEDIT);
    assert(events.back().text == "A\xF0\x9F\x98\x80\xE6\x97\xA5" "B");
    assert(events.back().cursorBegin == 5 && events.back().cursorEnd == 5);
    SendMessageW(hwnd, WM_IME_COMPOSITION, 0x672C, CS_INSERTCHAR);
    assert(events.size() == 15 && events.back().type == PUGL_TEXT_PREEDIT);
    assert(events.back().text == "A\xF0\x9F\x98\x80\xE6\x9C\xAC" "B");
    assert(events.back().cursorBegin == 8 && events.back().cursorEnd == 8);
    SendMessageW(hwnd, WM_IME_COMPOSITION, 0, GCS_RESULTSTR);
    assert(events.size() == 17 && events[15].type == PUGL_TEXT_COMMIT);
    assert(events[15].text == "\xE6\x97\xA5\xE6\x9C\xAC");
    assert(events.back().type == PUGL_TEXT_PREEDIT && events.back().text.empty());
    SendMessageW(hwnd, WM_IME_ENDCOMPOSITION, 0, 0);

    SendMessageW(hwnd, WM_IME_STARTCOMPOSITION, 0, 0);
    ime.preedit.clear();
    ime.cursor = IMM_ERROR_NODATA;
    SendMessageW(hwnd, WM_IME_COMPOSITION, L'x', CS_INSERTCHAR | CS_NOMOVECARET);
    assert(events.size() == 18 && events.back().text == "x" && events.back().cursorBegin == 0);
    SendMessageW(hwnd, WM_IME_COMPOSITION, 0, 0);
    SendMessageW(hwnd, WM_IME_ENDCOMPOSITION, 0, 0);
    assert(events.size() == 19 && events.back().type == PUGL_TEXT_PREEDIT && events.back().text.empty());
    assert(ime.contextAccesses == ime.contextReleases);

    assert(holdKey(hwnd, WM_KEYDOWN, WM_KEYUP) == "PrR");
    assert(holdKey(hwnd, WM_SYSKEYDOWN, WM_SYSKEYUP) == "PrR");
    assert(puglSetViewHint(view, PUGL_IGNORE_KEY_REPEAT, PUGL_TRUE) == PUGL_SUCCESS);
    assert(holdKey(hwnd, WM_KEYDOWN, WM_KEYUP) == "PR");
    assert(holdKey(hwnd, WM_SYSKEYDOWN, WM_SYSKEYUP) == "PR");
    checkEmbeddedKeys(world, &events);

    // Windows only closes the active window.
    assert(puglShow(view, PUGL_SHOW_PASSIVE) == PUGL_SUCCESS);
    SetActiveWindow(hwnd);
    assert(GetActiveWindow() == hwnd);
    viewProc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(recordCommand)));
    assert(pressWithAlt(hwnd, VK_F4, 0) == std::vector<WPARAM>{SC_CLOSE});
    assert(pressWithAlt(hwnd, VK_SPACE, L' ').empty());
    usesKeys = false;
    assert(pressWithAlt(hwnd, VK_F4, 0) == std::vector<WPARAM>{SC_CLOSE});
    assert(pressWithAlt(hwnd, VK_SPACE, L' ') == std::vector<WPARAM>{SC_KEYMENU});
    assert(pressWithAlt(hwnd, VK_SPACE, 0) == std::vector<WPARAM>{SC_KEYMENU}); // whenever the character comes
    assert(pressWithAlt(hwnd, VK_SPACE, L' ', false).empty());
    assert(pressWithAlt(hwnd, VK_MENU, 0).empty() && pressWithAlt(hwnd, 'B', L'b').empty());

    // The menu takes the keys' releases while it is open, so the view gets them when it closes.
    const auto closeMenu = [&](const bool releasedBefore) {
        const LPARAM space = 1 | (LPARAM(MapVirtualKeyW(VK_SPACE, MAPVK_VK_TO_VSC)) << 16) | (LPARAM(1) << 29);
        const LPARAM alt = 1 | (LPARAM(MapVirtualKeyW(VK_MENU, MAPVK_VK_TO_VSC)) << 16) | (LPARAM(1) << 29);
        keys.clear();
        SendMessageW(hwnd, WM_SYSKEYDOWN, VK_MENU, alt);
        SendMessageW(hwnd, WM_SYSKEYDOWN, VK_SPACE, space);
        assert(puglUpdate(world, 0) == PUGL_SUCCESS && keys == "PP");
        if (releasedBefore)
        {
            SendMessageW(hwnd, WM_SYSKEYUP, VK_SPACE, space | (LPARAM(3) << 30));
            SendMessageW(hwnd, WM_KEYUP, VK_MENU, alt | (LPARAM(3) << 30));
            assert(keys == "PPRR");
        }
        SendMessageW(hwnd, WM_ENTERMENULOOP, FALSE, 0);
        SendMessageW(hwnd, WM_EXITMENULOOP, FALSE, 0);
        assert(keys == "PPRR"); // at once, or they could come after the next press of the keys
        SendMessageW(hwnd, WM_EXITMENULOOP, FALSE, 0);
        assert(puglUpdate(world, 0) == PUGL_SUCCESS && keys == "PPRR");
    };
    closeMenu(false);
    closeMenu(true);

    // What the view calls when the menu closes can bring it the releases, or the next press of a key.
    const auto sendWhenMenuCloses = [&](const UINT message, const LPARAM bits) {
        SendMessageW(hwnd, WM_SYSKEYDOWN, VK_SPACE, 1 | (LPARAM(1) << 29));
        assert(puglUpdate(world, 0) == PUGL_SUCCESS);
        keys.clear();
        whenLoopEnds = [=] { SendMessageW(hwnd, message, VK_SPACE, 1 | bits); };
        SendMessageW(hwnd, WM_ENTERMENULOOP, FALSE, 0);
        SendMessageW(hwnd, WM_EXITMENULOOP, FALSE, 0);
        whenLoopEnds = nullptr;
        assert(puglUpdate(world, 0) == PUGL_SUCCESS);
        return keys;
    };
    assert(sendWhenMenuCloses(WM_KEYUP, LPARAM(3) << 30) == "RR"); // of Space and of Alt
    assert(sendWhenMenuCloses(WM_KEYDOWN, 0) == "PR"); // Space stays down, Alt goes up
    SendMessageW(hwnd, WM_KEYUP, VK_SPACE, 1 | (LPARAM(3) << 30));

    // A view that closes or hides its window with the keys makes another window the active one, which stays open.
    const HWND other = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 320, 240, nullptr, nullptr, nullptr, nullptr);
    assert(other);
    SetWindowLongPtrW(other, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(recordOtherCommand));
    SetActiveWindow(hwnd);
    assert(GetActiveWindow() == hwnd);
    activatedByKey = other;
    assert(pressWithAlt(hwnd, VK_F4, 0).empty() && GetActiveWindow() == other);
    activatedByKey = nullptr;
    DestroyWindow(other);
    SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(viewProc));

    puglFreeView(view);
    puglFreeWorld(world);
}
