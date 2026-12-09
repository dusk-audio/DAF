// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC

#undef NDEBUG

#include <winsock2.h>
#include <windows.h>
#include <imm.h>

#include <cassert>
#include <cstring>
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
    return PUGL_SUCCESS;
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

    puglFreeView(view);
    puglFreeWorld(world);
}
