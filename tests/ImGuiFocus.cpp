// Copyright (C) 2026 Dusk Audio
// SPDX-License-Identifier: ISC
#include "Application.hpp"
#include "Window.hpp"
#include "DearImGui.hpp"
#include "ImGuiNativeCursor.hpp"
#include "src/WindowPrivateData.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

START_NAMESPACE_DAF
class PluginWindow : public DGL::Window
{
public:
    explicit PluginWindow(DGL::Application& app) : Window(app) {}

    bool key(const DGL::Widget::KeyboardEvent& event)
    {
        return pData->onPuglKey(event);
    }
};
END_NAMESPACE_DAF

namespace
{
struct State
{
    bool ctrl = false, shift = false, alt = false, super = false;
    bool up = false, a = false, mouse = false;
    int clicks = 0;
    bool enter = false, keypadEnter = false;
    int characters = 0;
    float pressedAt = 0;
    bool drawsPreedit = false;
    float preeditRight = 0, fieldRight = 0;
};

class KeyTarget : public DGL::SubWidget
{
public:
    KeyTarget(DGL::Widget& parent, std::vector<const KeyTarget*>& history)
        : SubWidget(&parent), calls(history) {}

    bool consume = false;
    DGL::Window* modalToOpen = nullptr;

private:
    std::vector<const KeyTarget*>& calls;

    bool onKeyboard(const KeyboardEvent&) override
    {
        calls.push_back(this);
        if (modalToOpen != nullptr)
            modalToOpen->runAsModal();
        return consume;
    }
};

class Harness : public DGL::ImGuiTopLevelWidget
{
public:
    explicit Harness(DGL::Window& window) : DGL::ImGuiTopLevelWidget(window)
    {
        setSize(320, 240);
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.ConfigMacOSXBehaviors = false;
    }

    void key(unsigned int code, unsigned int modifiers, bool pressed)
    {
        KeyboardEvent event;
        event.key = code;
        event.mod = modifiers;
        event.press = pressed;
        onKeyboard(event);
    }

    void loseFocus()
    {
        FocusEvent event;
        onFocusChanged(event);
    }

    void character(unsigned int code)
    {
        CharacterInputEvent event;
        event.character = code;
        onCharacterInput(event);
    }

    void textInput(bool preedit, const char* text, int begin = -1, int end = -1)
    {
        onTextInput(TextInputEvent{preedit, text, begin, end});
    }

    bool textField = false;
    bool focusTextField = false;
    char text[128] = {};

    void mouse(bool pressed, unsigned time = 0)
    {
        MouseEvent event;
        event.button = DGL::kMouseButtonLeft;
        event.pos = {20, 20};
        event.press = pressed;
        event.time = time;
        onMouse(event);
    }

    void move(double x)
    {
        MotionEvent event;
        event.absolutePos = event.pos = {x, 20};
        onMotion(event);
    }

    float frameInterval = 0.0f;

    State frame()
    {
        onDisplay();
        return state;
    }

private:
    State state;
    void onImGuiPrepareFrame() override
    {
        if (frameInterval > 0.0f)
            ImGui::GetIO().DeltaTime = frameInterval;
    }

    void onImGuiDisplay() override
    {
        state.drawsPreedit = false;
        state.preeditRight = 0;
        if (textField)
        {
            ImGui::Begin("Text entry");
            if (focusTextField)
            {
                ImGui::SetKeyboardFocusHere();
                focusTextField = false;
            }
            ImGui::SetNextItemWidth(84.0f);
            const ImU32 previewColor = IM_COL32(52, 123, 218, 255);
            ImGui::PushStyleColor(ImGuiCol_FrameBgActive, previewColor);
            ImDrawList* const drawList = ImGui::GetWindowDrawList();
            const int firstVertex = drawList->VtxBuffer.Size;
            ImGui::InputText("##Input", text, sizeof(text));
            ImGui::PopStyleColor();
            state.fieldRight = ImGui::GetItemRectMax().x;
            for (int i = firstVertex; i < drawList->VtxBuffer.Size; ++i)
            {
                const ImDrawVert& vertex = drawList->VtxBuffer[i];
                if (vertex.col == previewColor)
                {
                    state.drawsPreedit = true;
                    state.preeditRight = std::max(state.preeditRight, vertex.pos.x);
                }
            }
            ImGui::End();
        }

        const auto& io = ImGui::GetIO();
        state.ctrl = io.KeyCtrl;
        state.shift = io.KeyShift;
        state.alt = io.KeyAlt;
        state.super = io.KeySuper;
        state.up = ImGui::IsKeyPressed(ImGuiKey_UpArrow, false);
        state.a = ImGui::IsKeyDown(ImGuiKey_A);
        state.enter = ImGui::IsKeyDown(ImGuiKey_Enter);
        state.keypadEnter = ImGui::IsKeyDown(ImGuiKey_KeypadEnter);
        state.mouse = io.MouseDown[0];
        state.clicks = ImGui::GetMouseClickedCount(ImGuiMouseButton_Left);
        state.pressedAt = io.MouseClickedPos[0].x;
        state.characters = io.InputQueueCharacters.Size;
    }
};
}

int main()
{
    DGL::Application app;
    DAF_NAMESPACE::PluginWindow window(app);
    window.setSize(320, 240);
    int checks = 0, failures = 0;
    const auto check = [&](bool ok, const char* message)
    {
        ++checks;
        if (!ok) { ++failures; std::fprintf(stderr, "FAIL: %s\n", message); }
    };
    const unsigned int modifiers[] = {DGL::kModifierControl, DGL::kModifierShift,
        DGL::kModifierAlt, DGL::kModifierSuper,
        DGL::kModifierControl | DGL::kModifierShift | DGL::kModifierAlt | DGL::kModifierSuper};
    {
        DGL::TopLevelWidget root(window);
        std::vector<const KeyTarget*> calls;
        KeyTarget owner(root, calls);
        KeyTarget other(root, calls);
        check(owner.startTextInput({10, 20, 1, 16}), "a key handler owns the text-input session");
        DGL::Widget::KeyboardEvent key;
        key.press = true;
        key.key = DGL::kKeyUp;
        check(!window.key(key) && calls == std::vector<const KeyTarget*>{&owner, &other},
              "a declined key reaches the remaining widgets after the owner without duplication");
        calls.clear();
        owner.consume = true;
        check(window.key(key) && calls == std::vector<const KeyTarget*>{&owner},
              "a key consumed by the owner stops propagation");
    }
    {
        DAF_NAMESPACE::PluginWindow parent(app);
        DGL::Window modal(app, parent);
        DGL::TopLevelWidget root(parent);
        std::vector<const KeyTarget*> calls;
        KeyTarget owner(root, calls);
        KeyTarget other(root, calls);
        owner.modalToOpen = &modal;
        check(owner.startTextInput({10, 20, 1, 16}), "the modal opener owns the text-input session");
        DGL::Widget::KeyboardEvent key;
        key.press = true;
        key.key = DGL::kKeyEscape;
        check(parent.key(key) && modal.isVisible() && calls == std::vector<const KeyTarget*>{&owner},
              "a modal opened by the owner blocks fallback through the parent");
        modal.close();
        parent.close();
    }
    const DGL::Window::ScopedGraphicsContext context(window);
    {
        Harness view(window);
        view.textField = true;
        view.focusTextField = true;
        for (unsigned i = 0; i < 4 && !view.isTextInputActive(); ++i)
            view.frame();
        check(view.isTextInputActive(), "an active ImGui field starts a DGL text-input session");

        const char* const composed = "\xe6\x97\xa5\xe6\x9c\xac\xf0\x9f\x8e\xb9";
        view.textInput(true, composed, 3, 6);
        view.frame();
        check(view.text[0] == '\0', "preedit leaves the committed text buffer untouched");
        const std::string widePreedit(128, 'W');
        view.textInput(true, widePreedit.c_str(), 128, 128);
        const auto scrolled = view.frame();
        check(scrolled.drawsPreedit && scrolled.preeditRight <= scrolled.fieldRight,
              "the rendered end of a long preedit stays inside the field");
        view.textInput(false, composed);
        view.frame();
        check(std::strcmp(view.text, composed) == 0, "a whole UTF-8 commit reaches InputText");

        DGL::SubWidget child(&view);
        check(child.startTextInput({10, 20, 1, 16}), "a second widget takes the text-input session");
        view.frame();
        check(child.isTextInputActive() && !view.isTextInputActive(),
              "an existing ImGui field does not reclaim a session from its new owner");
        child.stopTextInput();
        view.frame();
        check(view.isTextInputActive(), "the unchanged ImGui field resumes when the child releases the session");
        view.textInput(true, composed, 6, 6);
        child.startTextInput({10, 20, 1, 16});
        view.startTextInput({10, 20, 1, 16});
        check(!view.frame().drawsPreedit, "a retired preview is cleared after ownership changes between frames");
        child.startTextInput({10, 20, 1, 16});
        static_cast<DGL::Widget&>(view).hide();
        check(!child.isTextInputActive(), "hiding a parent stops its descendant's text-input session");
        check(!child.startTextInput({10, 20, 1, 16}), "a hidden widget cannot start text input");
    }
    {
        Harness view(window);
        view.frame();
        view.key('a', 0, true);
        view.character('a');
        view.loseFocus();
        const auto lost = view.frame();
        check(!lost.a && lost.characters == 0, "queued key or text input survived focus loss");
        view.character('b');
        check(view.frame().characters == 1, "text input after focus return was discarded");
    }
    for (const auto modifier : modifiers)
    {
        Harness view(window);
        view.frame();
        view.key('a', modifier, true);
        view.loseFocus();
        const auto lost = view.frame();
        check(!lost.ctrl && !lost.shift && !lost.alt && !lost.super,
              "a queued modifier returned on the first frame after focus loss");
        view.key('a', 0, false);
        view.frame();
        view.key(DGL::kKeyUp, 0, true);
        const auto state = view.frame();
        check(state.up && !state.ctrl && !state.shift && !state.alt && !state.super,
              "a queued modifier survived focus loss and its release");
    }
    for (const auto modifier : modifiers)
    {
        Harness view(window);
        view.frame();
        view.key('a', modifier, true);
        view.frame();
        view.loseFocus();
        view.key(DGL::kKeyUp, modifier, true);
        const auto state = view.frame();
        check(state.up
              && state.ctrl == ((modifier & DGL::kModifierControl) != 0)
              && state.shift == ((modifier & DGL::kModifierShift) != 0)
              && state.alt == ((modifier & DGL::kModifierAlt) != 0)
              && state.super == ((modifier & DGL::kModifierSuper) != 0),
              "a modifier still held on focus return was not restored");
    }
    {
        Harness view(window);
        view.frame();
        view.mouse(true);
        view.key('a', DGL::kModifierControl, true);
        view.loseFocus();
        const auto state = view.frame();
        check(state.mouse && !state.ctrl,
              "focus loss did not preserve a queued mouse press while clearing keyboard events");
        view.mouse(false);
        check(!view.frame().mouse, "queued mouse release did not finish the drag");
    }
    {
        Harness view(window);
        view.frame();
        view.mouse(true);
        check(view.frame().mouse, "mouse press did not reach the adapter");
        view.loseFocus();
        check(view.frame().mouse, "keyboard focus loss cancelled a mouse drag");
        view.mouse(false);
        check(!view.frame().mouse, "mouse release did not finish the drag");
    }
    {
        // The second press already has a frame time. Only the third needs one
        // after focus loss filters the intervening key and text events.
        Harness view(window);
        view.frameInterval = 0.5f;
        view.frame();
        view.mouse(true);
        view.mouse(false);
        view.mouse(true);
        view.mouse(false);
        check(view.frame().clicks == 1, "the first queued press starts a click sequence");
        view.key('a', 0, true);
        view.character('a');
        view.mouse(true);
        view.loseFocus();
        view.frame();
        check(view.frame().clicks == 2, "focus loss preserves the deferred double-click");
        view.frame();
        check(view.frame().clicks == 1, "the later press starts a new sequence after focus loss");
    }
    {
        Harness view(window);
        view.frameInterval = 0.2f;
        view.frame();
        view.mouse(true, 0xffffff80u);
        view.frame();
        view.mouse(false, 0xffffff90u);
        view.frame();
        view.mouse(true, 40);
        check(view.frame().clicks == 2, "a quick pair across timestamp rollover survives slow frames");
        view.mouse(false, 60);
        view.frame();
        view.frameInterval = 0.01f;
        view.mouse(true, 1000);
        view.mouse(false, 1020);
        view.mouse(true, 1500);
        view.mouse(false, 1520);
        view.frame();
        view.frame();
        check(view.frame().clicks == 1, "a pair queued together still respects the DGL time gap");
        view.frame();
    }
    {
        // A widget that moves under a pointer hears of no motion, and has another part of it there.
        Harness view(window);
        view.move(100);
        view.frame();
        view.mouse(true);
        check(view.frame().pressedAt == 20.0f, "a press went to where the pointer was before the widget moved");
    }
    {
        Harness view(window);
        view.frame();
        view.key(DGL::kKeyPadEnter, 0, true);
        const auto keypad = view.frame();
        check(keypad.keypadEnter && !keypad.enter, "keypad Enter press reached the wrong ImGui key");
        view.key(DGL::kKeyPadEnter, 0, false);
        check(!view.frame().keypadEnter, "keypad Enter release was discarded");
        view.key(DGL::kKeyEnter, 0, true);
        const auto enter = view.frame();
        check(enter.enter && !enter.keypadEnter, "main Enter press reached the wrong ImGui key");
    }
    {
        Harness view(window);
        view.frame();
        view.mouse(true);
        view.frame();
        view.move(-20);
        check(view.frame().mouse, "drag motion outside the window released an ImGui button");
        view.move(-1e31);
        check(!view.frame().mouse, "native pointer leave left an ImGui button stuck");
    }
    {
        constexpr DGL::MouseCursor expected[] = {
            DGL::kMouseCursorArrow,
            DGL::kMouseCursorCaret,
            DGL::kMouseCursorAllScroll,
            DGL::kMouseCursorUpDown,
            DGL::kMouseCursorLeftRight,
            DGL::kMouseCursorUpRightDownLeft,
            DGL::kMouseCursorUpLeftDownRight,
            DGL::kMouseCursorHand,
            DGL::kMouseCursorArrow, // Wait
            DGL::kMouseCursorArrow, // Progress
            DGL::kMouseCursorNotAllowed,
            DGL::kMouseCursorGrab,
            DGL::kMouseCursorGrabbing,
        };
        static_assert(sizeof(expected) / sizeof(expected[0]) == ImGuiMouseCursor_COUNT,
                      "check every ImGui cursor");
        for (int cursor = ImGuiMouseCursor_Arrow; cursor < ImGuiMouseCursor_COUNT; ++cursor)
        {
            ++checks;
            if (DGL::mapImGuiMouseCursor(cursor) != expected[cursor])
            {
                ++failures;
                std::fprintf(stderr, "FAIL: incorrect DGL mapping for ImGui cursor %d\n", cursor);
            }
        }
        check(DGL::mapImGuiMouseCursor(ImGuiMouseCursor_None) == DGL::kMouseCursorNone,
              "ImGui cursor None did not map to a hidden pointer");

        DGL::ImGuiNativeCursor native;
        ImGuiIO io;
        DGL::MouseCursor applied = DGL::kMouseCursorNone;
        int calls = 0;
        const auto apply = [&](DGL::MouseCursor cursor) { applied = cursor; ++calls; };
        native.update(ImGuiMouseCursor_Arrow, io, apply);
        native.update(ImGuiMouseCursor_Arrow, io, apply);
        native.update(ImGuiMouseCursor_Wait, io, apply);
        check(calls == 1 && applied == DGL::kMouseCursorArrow, "native cursor received redundant updates");
        native.update(ImGuiMouseCursor_Grab, io, apply);
        check(calls == 2 && applied == DGL::kMouseCursorGrab, "native cursor missed a changed shape");
        io.MouseDrawCursor = true;
        native.update(ImGuiMouseCursor_Grab, io, apply);
        check(calls == 3 && applied == DGL::kMouseCursorNone, "software cursor did not hide the pointer");
        io.MouseDrawCursor = false;
        io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
        native.update(ImGuiMouseCursor_Grabbing, io, apply);
        check(calls == 3, "native cursor changed despite the ImGui opt-out");
        io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
        native.update(ImGuiMouseCursor_Grabbing, io, apply);
        check(calls == 4 && applied == DGL::kMouseCursorGrabbing, "native cursor did not resume after opt-out");
    }
    {
        DGL::TopLevelWidget parent(window);
        DGL::SubWidget left(&parent), right(&parent);
        DGL::ImGuiWindowCursor cursor;
        cursor.addWidget();
        cursor.addWidget();

        ImGuiIO io;
        int calls = 0;
        DGL::MouseCursor applied = DGL::kMouseCursorArrow;
        const auto setCursor = [&](DGL::MouseCursor shape) { applied = shape; ++calls; };
        const auto draw = [&](ImGuiMouseCursor leftShape, ImGuiMouseCursor rightShape) {
            cursor.update(&left, leftShape, io, setCursor);
            cursor.update(&right, rightShape, io, setCursor);
        };
        const auto motion = [&](double x, bool leftHovered, bool rightHovered) {
            DGL::Widget::MotionEvent event;
            event.absolutePos = {x, 20};
            cursor.motion(&right, event, rightHovered);
            cursor.motion(&left, event, leftHovered);
        };

        motion(160, false, true);
        draw(ImGuiMouseCursor_Arrow, ImGuiMouseCursor_TextInput);
        check(calls == 1 && applied == DGL::kMouseCursorCaret, "right sibling did not own hover");
        motion(20, true, false);
        draw(ImGuiMouseCursor_TextInput, ImGuiMouseCursor_Arrow);
        draw(ImGuiMouseCursor_TextInput, ImGuiMouseCursor_Arrow);
        check(calls == 1 && applied == DGL::kMouseCursorCaret,
              "inactive sibling overwrote the caret or identical ownership changes updated it");

        DGL::Widget::MouseEvent click;
        click.absolutePos = {20, 20};
        click.button = DGL::kMouseButtonLeft;
        click.press = true;
        check(!cursor.mouse(&right, click, false) && cursor.mouse(&left, click, true),
              "the press did not reach the hovered sibling alone");
        motion(160, false, true);
        draw(ImGuiMouseCursor_Grabbing, ImGuiMouseCursor_TextInput);
        check(calls == 2 && applied == DGL::kMouseCursorGrabbing, "sibling took cursor during drag");
        click.absolutePos = {160, 20};
        click.press = false;
        check(!cursor.mouse(&right, click, true) && cursor.mouse(&left, click, false),
              "release over a sibling did not reach the drag owner");
        draw(ImGuiMouseCursor_Grabbing, ImGuiMouseCursor_TextInput);
        check(calls == 3 && applied == DGL::kMouseCursorCaret, "hover did not regain cursor after drag");

        // The left sibling is raised over the pointer, which does not move.
        click.press = true;
        check(cursor.mouse(&left, click, true) && !cursor.mouse(&right, click, true),
              "the press did not reach a sibling raised over the hovered one");
        click.press = false;
        check(cursor.mouse(&left, click, true) && !cursor.mouse(&right, click, true),
              "the release did not follow the press to the raised sibling");

        motion(80, true, true);
        draw(ImGuiMouseCursor_Grab, ImGuiMouseCursor_TextInput);
        check(calls == 3 && applied == DGL::kMouseCursorCaret, "back sibling overrode front sibling");
        motion(-1e31, false, false);
        draw(ImGuiMouseCursor_Grabbing, ImGuiMouseCursor_TextInput);
        check(calls == 4 && applied == DGL::kMouseCursorArrow, "window leave did not release cursor ownership");
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
