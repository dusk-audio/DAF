/*
 * Dusk Audio Framework (DAF)
 * Copyright (C) 2026 Dusk Audio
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

/* The Dusk widget kit driven headless: a real Dear ImGui context with no window and no
 * renderer, fed pointer and key events frame by frame the way the DGL bridge feeds them,
 * and checked by what the widgets return and what they put in the draw list. */

#define DAF_TEST_NO_DGL
#include "tests.hpp"

#include "widgets/imgui/DearImGui/imgui.cpp"
#include "widgets/imgui/DearImGui/imgui_draw.cpp"
#include "widgets/imgui/DearImGui/imgui_tables.cpp"
#include "widgets/imgui/DearImGui/imgui_widgets.cpp"
#include "widgets/dusk/DuskWidgets.cpp"
#include "dgl/src/Resources.cpp"
#include "dgl/src/ResourcesBold.cpp"

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace dw = DuskWidgets;

// --------------------------------------------------------------------------------------------------------------------

static bool approx(const float a, const float b, const float tolerance = 1.0e-4f)
{
    return std::fabs(a - b) <= tolerance;
}

// One Dear ImGui context per test, so a click in one test cannot pair with a click in
// the next into a double-click.
class Harness
{
public:
    Harness()
    {
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io(ImGui::GetIO());
        io.IniFilename = nullptr;
        io.LogFilename = nullptr;
        io.DisplaySize = ImVec2(600.0f, 600.0f);
        io.DeltaTime = 1.0f / 60.0f;
        // The modifier keys as Linux and Windows report them; macOS swaps Cmd and Ctrl
        // before the kit sees them.
        io.ConfigMacOSXBehaviors = false;
        // Lines drawn from the atlas would sample it away from the white pixel and read as
        // text to glyphVertices().
        ImGui::GetStyle().AntiAliasedLinesUseTex = false;

        ImFont* const font = io.Fonts->AddFontDefault();
        knobs.reserve(*io.Fonts, 64);
        io.Fonts->Build();
        knobs.rasterise(*io.Fonts);
        io.Fonts->SetTexID((ImTextureID) 1);

        fonts.caption = fonts.label = fonts.pill = fonts.band = font;
        fonts.title = fonts.value = fonts.valueLarge = fonts.textEntry = font;
    }

    ~Harness()
    {
        ImGui::DestroyContext();
    }

    void move(const float x, const float y) { ImGui::GetIO().AddMousePosEvent(x, y); }
    void button(const int which, const bool down) { ImGui::GetIO().AddMouseButtonEvent(which, down); }
    void key(const ImGuiKey which, const bool down) { ImGui::GetIO().AddKeyEvent(which, down); }
    void wheel(const float notches) { ImGui::GetIO().AddMouseWheelEvent(0.0f, notches); }
    void type(const char* const text) { ImGui::GetIO().AddInputCharactersUTF8(text); }

    // Runs one frame, drawing whatever `draw` submits, and keeps its vertices.
    template <typename Draw>
    void frame(const Draw& draw)
    {
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::Begin("##widgets", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
                     | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoBackground);

        dw::Context ctx;
        ctx.dl = ImGui::GetWindowDrawList();
        ctx.theme = &theme;
        ctx.fonts = &fonts;
        ctx.knobAtlas = &knobs;
        ctx.drag = withDrag ? &drag : nullptr;
        ctx.entry = withEntry ? &entry : nullptr;
        ctx.scale = 1.0f;

        draw(ctx);
        textFieldOpen = ctx.textFieldOpen;
        shortcuts = dw::shortcutsAvailable(ctx);
        vertices.assign(ctx.dl->VtxBuffer.begin(), ctx.dl->VtxBuffer.end());

        ImGui::End();
        ImGui::Render();
    }

    template <typename Draw>
    void frames(const int count, const Draw& draw)
    {
        for (int i = 0; i < count; ++i)
            frame(draw);
    }

    bool hasColour(const ImU32 colour) const
    {
        for (size_t i = 0; i < vertices.size(); ++i)
            if (vertices[i].col == colour)
                return true;
        return false;
    }

    // Vertices that sample the atlas away from its white pixel: text, here.
    int glyphVertices() const
    {
        const ImVec2 white = ImGui::GetFontTexUvWhitePixel();
        int count = 0;
        for (size_t i = 0; i < vertices.size(); ++i)
            if (vertices[i].uv.x != white.x || vertices[i].uv.y != white.y)
                ++count;
        return count;
    }

    // Text vertices, as glyphVertices() counts them, between two x positions.
    bool glyphsBetween(const float left, const float right) const
    {
        const ImVec2 white = ImGui::GetFontTexUvWhitePixel();
        for (size_t i = 0; i < vertices.size(); ++i)
        {
            if (vertices[i].uv.x == white.x && vertices[i].uv.y == white.y)
                continue;
            if (!(vertices[i].pos.x >= left - 0.5f && vertices[i].pos.x <= right + 0.5f))
            {
                d_stderr2("glyph vertex outside its room: %f", (double) vertices[i].pos.x);
                return false;
            }
        }
        return true;
    }

    bool allInside(const ImVec2 tl, const ImVec2 br, const float slack) const
    {
        for (size_t i = 0; i < vertices.size(); ++i)
        {
            const ImVec2 p = vertices[i].pos;
            // a range check rather than isnan, the tests are built with -ffast-math
            if (!(p.x >= tl.x - slack && p.x <= br.x + slack && p.y >= tl.y - slack && p.y <= br.y + slack))
            {
                d_stderr2("vertex outside the widget: %f %f", (double) p.x, (double) p.y);
                return false;
            }
        }
        return true;
    }

    dw::Theme theme;
    dw::Fonts fonts;
    dw::KnobAtlas knobs;
    dw::DragState drag;
    dw::EntryState entry;
    bool withDrag = true;
    bool withEntry = true;
    bool textFieldOpen = false;
    bool shortcuts = true;
    std::vector<ImDrawVert> vertices;
};

// --------------------------------------------------------------------------------------------------------------------
// Range

// Dusk Studio's EqKnobTravel, which the anchor law has to reproduce: knob position to
// value through the table, and back.
static float eqValueAt(const float* const a, const int count, const bool reversed, float position)
{
    const int last = count - 1;
    position = position < 0.0f ? 0.0f : (position > 1.0f ? 1.0f : position);
    const float turned = position * (float) last;
    const float x = reversed ? (float) last - turned : turned;
    const int i = (int) x < last - 1 ? (int) x : last - 1;
    return a[i] + (x - (float) i) * (a[i + 1] - a[i]);
}

static float eqPositionOf(const float* const a, const int count, const bool reversed, const float value)
{
    const int last = count - 1;
    float x = 0.0f;
    if (!(value < a[last]))
        x = (float) last;
    else if (value > a[0])
    {
        int i = 0;
        while (value > a[i + 1])
            ++i;
        x = (float) i + (value - a[i]) / (a[i + 1] - a[i]);
    }
    return (reversed ? (float) last - x : x) / (float) last;
}

static int testRangeAnchors()
{
    static const float rising[] = { 20.0f, 30.0f, 60.0f, 100.0f, 200.0f };
    const dw::Range freq = dw::Range::withAnchors(rising, 5);

    DAF_ASSERT_EQUAL(approx(freq.start, 20.0f) && approx(freq.end, 200.0f), true, "an anchor range spans its table");
    DAF_ASSERT_EQUAL(approx(freq.toNorm(20.0f), 0.0f), true, "first anchor at the start of the travel");
    DAF_ASSERT_EQUAL(approx(freq.toNorm(200.0f), 1.0f), true, "last anchor at the end of the travel");
    DAF_ASSERT_EQUAL(approx(freq.toNorm(60.0f), 0.5f), true, "middle anchor at the middle");
    DAF_ASSERT_EQUAL(approx(freq.toNorm(45.0f), 0.375f), true, "linear between two anchors");
    DAF_ASSERT_EQUAL(approx(freq.fromNorm(0.375f), 45.0f), true, "and back");
    DAF_ASSERT_EQUAL(approx(freq.toNorm(5.0f), 0.0f), true, "a value under the table rests on its start");
    DAF_ASSERT_EQUAL(approx(freq.toNorm(5000.0f), 1.0f), true, "a value over the table rests on its end");
    DAF_ASSERT_EQUAL(approx(freq.fromNorm(-1.0f), 20.0f) && approx(freq.fromNorm(2.0f), 200.0f), true,
                     "travel past the ends clamps");

    const dw::Range q = dw::Range::withAnchors(rising, 5, true);
    DAF_ASSERT_EQUAL(approx(q.start, 200.0f) && approx(q.end, 20.0f), true, "a reversed table starts at its end");
    DAF_ASSERT_EQUAL(approx(q.toNorm(200.0f), 0.0f) && approx(q.toNorm(20.0f), 1.0f), true,
                     "a reversed table turns the other way");
    DAF_ASSERT_EQUAL(approx(q.fromNorm(0.25f), 100.0f), true, "a quarter of a reversed table");

    static const float falling[] = { 8.0f, 4.0f, 2.0f, 1.0f };
    const dw::Range down = dw::Range::withAnchors(falling, 4);
    DAF_ASSERT_EQUAL(approx(down.toNorm(8.0f), 0.0f) && approx(down.toNorm(1.0f), 1.0f), true,
                     "a falling table reads from its first anchor");
    DAF_ASSERT_EQUAL(approx(down.toNorm(3.0f), 0.5f), true, "between two falling anchors");
    DAF_ASSERT_EQUAL(approx(down.fromNorm(0.5f), 3.0f), true, "and back");
    DAF_ASSERT_EQUAL(approx(down.toNorm(0.5f), 1.0f) && approx(down.toNorm(9.0f), 0.0f), true,
                     "a falling table clamps the right way round");

    static const float flat[] = { 1.0f, 2.0f, 2.0f, 3.0f };
    const dw::Range run = dw::Range::withAnchors(flat, 4);
    DAF_ASSERT_EQUAL(approx(run.toNorm(2.0f), 1.0f / 3.0f), true, "a run of equal anchors reads its first");
    DAF_ASSERT_EQUAL(approx(run.fromNorm(0.5f), 2.0f), true, "a flat run holds its value");

    static const float one[] = { 5.0f };
    const dw::Range single = dw::Range::withAnchors(one, 1);
    DAF_ASSERT_EQUAL(approx(single.toNorm(0.5f), 0.5f), true, "a one-anchor table is no law at all");

    // A 21-anchor frequency table and its Q, against the travel Dusk Studio's EQ knobs have.
    float table[21];
    for (int i = 0; i < 21; ++i)
        table[i] = 30.0f * std::pow(2.0f, (float) i * 0.45f) + (float) (i % 3);
    for (int pass = 0; pass < 2; ++pass)
    {
        const bool reversed = pass == 1;
        const dw::Range law = dw::Range::withAnchors(table, 21, reversed);
        for (int step = 0; step <= 200; ++step)
        {
            const float position = (float) step / 200.0f;
            const float expected = eqValueAt(table, 21, reversed, position);
            DAF_ASSERT_EQUAL(approx(law.fromNorm(position), expected, expected * 1.0e-5f), true,
                             "travel to value matches EqKnobTravel");
            DAF_ASSERT_EQUAL(approx(law.toNorm(expected), eqPositionOf(table, 21, reversed, expected), 1.0e-4f),
                             true, "value to travel matches EqKnobTravel");
        }
    }

    // The skew law is untouched.
    const dw::Range fader = dw::Range::withMidPoint(-90.0f, 6.0f, -12.0f);
    DAF_ASSERT_EQUAL(approx(fader.toNorm(-12.0f), 0.5f), true, "the mid-point skew still centres");
    DAF_ASSERT_EQUAL(approx(fader.fromNorm(fader.toNorm(-24.0f)), -24.0f, 1.0e-3f), true, "and round-trips");
    return 0;
}

static int testRangeInterval()
{
    const dw::Range faderDb = dw::Range(-100.0f, 12.0f).withInterval(0.1f);
    DAF_ASSERT_EQUAL(faderDb.snap(-4.23f) == -4.2f, true, "a tenth lands on the float a user typing -4.2 gets");
    DAF_ASSERT_EQUAL(faderDb.snap(-4.25f) == -4.2f || faderDb.snap(-4.25f) == -4.3f, true, "half a step rounds");
    DAF_ASSERT_EQUAL(faderDb.snap(0.04f) == 0.0f, true, "zero is on the grid");
    DAF_ASSERT_EQUAL(faderDb.snap(13.0f) == 12.0f && faderDb.snap(-101.0f) == -100.0f, true, "snapping clamps");

    const dw::Range choice = dw::Range(0.0f, 3.0f).withInterval(1.0f);
    DAF_ASSERT_EQUAL(choice.snap(1.6f) == 2.0f && choice.snap(1.4f) == 1.0f, true, "a choice snaps to the nearest");
    DAF_ASSERT_EQUAL(choice.snap(-0.4f) == 0.0f && choice.snap(3.4f) == 3.0f, true, "and stays in range");

    const dw::Range inverted = dw::Range(3.0f, 0.0f).withInterval(1.0f);
    DAF_ASSERT_EQUAL(inverted.snap(1.4f) == 1.0f && inverted.snap(4.0f) == 3.0f, true,
                     "an inverted range snaps from its lower end");

    const dw::Range thirds = dw::Range(0.0f, 1.0f).withInterval(0.3f);
    DAF_ASSERT_EQUAL(approx(thirds.snap(0.5f), 0.6f, 1.0e-6f) && approx(thirds.snap(0.95f), 0.9f, 1.0e-6f), true,
                     "an interval that is not a fraction of one snaps by multiples");
    DAF_ASSERT_EQUAL(approx(thirds.snap(1.2f), 0.9f, 1.0e-6f) && approx(thirds.snap(1.0f), 0.9f, 1.0e-6f), true,
                     "past the last step inside the range, a value rests on that step, not on the end");
    for (int i = -20; i <= 140; ++i)
    {
        const float once = thirds.snap((float) i * 0.01f);
        DAF_ASSERT_EQUAL(approx(thirds.snap(once), once, 0.0f), true, "a snapped value snaps to itself");
    }
    const dw::Range dividing = dw::Range(0.0f, 0.9f).withInterval(0.3f);
    DAF_ASSERT_EQUAL(dividing.snap(1.0f) == 0.9f && dividing.snap(0.9f) == 0.9f, true,
                     "an interval that divides the span keeps the end exactly");
    const dw::Range farFromZero = dw::Range(1000.0f, 1000.3f).withInterval(0.1f);
    DAF_ASSERT_EQUAL(farFromZero.snap(1000.3f) == 1000.3f && farFromZero.snap(1001.0f) == 1000.3f, true,
                     "so does an end far from zero, whose float is further from the grid");
    const dw::Range shortOfTenth = dw::Range(1000.0f, 1000.09985f).withInterval(0.1f);
    const dw::Range tenthFarFromZero = dw::Range(1000.0f, 1000.1f).withInterval(0.1f);
    DAF_ASSERT_EQUAL(shortOfTenth.snap(1001.0f) == 1000.0f && tenthFarFromZero.snap(1001.0f) == 1000.1f, true,
                     "an end two float steps short of a step is off the grid, one a hair short is on it");
    const dw::Range shortOfOne = dw::Range(0.0f, 0.99995f).withInterval(1.0f);
    DAF_ASSERT_EQUAL(shortOfOne.snap(1.0f) == 0.0f && shortOfOne.snap(0.7f) == 0.0f, true,
                     "an end short of a step by more than rounding is not on the grid");

    const dw::Range nearTenth = dw::Range(0.0f, 20.0f).withInterval(0.10005f);
    DAF_ASSERT_EQUAL(approx(nearTenth.snap(10.005f), 10.005f, 1.0e-4f), true,
                     "an interval near a tenth keeps its own grid");

    const dw::Range none = dw::Range(0.0f, 1.0f).withInterval(-1.0f);
    DAF_ASSERT_EQUAL(none.interval == 0.0f && approx(none.snap(0.123f), 0.123f, 0.0f), true,
                     "no interval only clamps");

    static const float anchors[] = { 0.5f, 1.0f, 2.0f, 4.0f };
    const dw::Range qRange = dw::Range::withAnchors(anchors, 4, true).withInterval(0.01f);
    DAF_ASSERT_EQUAL(qRange.anchors == anchors && qRange.reversed, true, "an interval keeps the anchor law");
    DAF_ASSERT_EQUAL(approx(qRange.snap(1.234f), 1.23f, 1.0e-6f), true, "snapping an anchor range");
    return 0;
}

// --------------------------------------------------------------------------------------------------------------------
// knob

namespace
{
// A knob at (100, 100) the way a view drives one: the value it returns goes back in.
struct KnobRig
{
    Harness& gui;
    dw::Range range;
    dw::KnobStyle style;
    float value;
    float defaultValue;
    dw::KnobResult last;
    bool everChanged = false;
    bool everReset = false;
    bool everRight = false;

    KnobRig(Harness& harness, const dw::Range& r, const float v, const float d)
        : gui(harness), range(r), value(v), defaultValue(d) {}

    void step()
    {
        gui.frame([this](dw::Context& ctx) {
            last = dw::knob(ctx, "##knob", ImVec2(100.0f, 100.0f), 20.0f, value, range, defaultValue, style);
            if (last.changed)
                value = last.value;
            everChanged = everChanged || last.changed;
            everReset = everReset || last.reset;
            everRight = everRight || last.rightClicked;
        });
    }

    void press() { gui.button(ImGuiMouseButton_Left, true); step(); }
    void release() { gui.button(ImGuiMouseButton_Left, false); step(); }
    void moveTo(const float x, const float y) { gui.move(x, y); step(); }
};
}

static int testKnobDrag()
{
    {
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 1.0f), 0.5f, 0.25f);
        knob.moveTo(100.0f, 100.0f);
        knob.press();
        knob.step();
        knob.release();
        DAF_ASSERT_EQUAL(knob.everChanged, false, "a click that does not move leaves the value alone");
        DAF_ASSERT_EQUAL(approx(knob.value, 0.5f, 0.0f), true, "not even by a round trip through the law");
    }
    {
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 1.0f), 0.5f, 0.25f);
        knob.moveTo(100.0f, 100.0f);
        knob.press();
        DAF_ASSERT_EQUAL(knob.last.dragging, true, "a press starts the drag");
        knob.moveTo(100.0f, 86.0f);
        DAF_ASSERT_EQUAL(approx(knob.value, 0.6f), true, "14 px of a 140 px travel turns a tenth");
        knob.moveTo(100.0f, -500.0f);
        DAF_ASSERT_EQUAL(approx(knob.value, 1.0f), true, "dragging past the end stops there");
        knob.moveTo(100.0f, -486.0f);
        DAF_ASSERT_EQUAL(approx(knob.value, 1.0f), true, "and comes back only once the pointer does");
        knob.release();
        DAF_ASSERT_EQUAL(knob.last.dragging, false, "a release ends it");
    }

    // Shift, Ctrl and Super (Cmd where ImGui does not swap it to Ctrl) each turn it fine.
    const ImGuiKey fineKeys[] = { ImGuiMod_Shift, ImGuiMod_Ctrl, ImGuiMod_Super };
    for (int i = 0; i < 3; ++i)
    {
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 1.0f), 0.5f, 0.25f);
        knob.moveTo(100.0f, 100.0f);
        gui.key(fineKeys[i], true);
        knob.press();
        knob.moveTo(100.0f, 86.0f);
        DAF_ASSERT_EQUAL(approx(knob.value, 0.525f), true, "a fine drag turns a quarter as far");
        gui.key(fineKeys[i], false);
        knob.step();
        DAF_ASSERT_EQUAL(approx(knob.value, 0.525f), true, "letting go of the modifier does not jump");
        knob.moveTo(100.0f, 72.0f);
        DAF_ASSERT_EQUAL(approx(knob.value, 0.625f), true, "then the drag goes on at full rate");
        knob.release();
    }
    {
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 1.0f), 0.5f, 0.25f);
        knob.moveTo(100.0f, 100.0f);
        knob.press();
        knob.moveTo(100.0f, 86.0f);
        gui.key(ImGuiMod_Ctrl, true);
        knob.step();
        DAF_ASSERT_EQUAL(approx(knob.value, 0.6f), true, "pressing the modifier part way does not jump");
        knob.moveTo(100.0f, 72.0f);
        DAF_ASSERT_EQUAL(approx(knob.value, 0.625f), true, "it only slows what follows");
        knob.release();
    }
    {
        // A stepped knob snaps as it is dragged.
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 3.0f).withInterval(1.0f), 1.0f, 0.0f);
        knob.moveTo(100.0f, 100.0f);
        knob.press();
        knob.moveTo(100.0f, 90.0f);
        DAF_ASSERT_EQUAL(approx(knob.value, 1.0f, 0.0f), true, "under half a step stays put");
        knob.moveTo(100.0f, 40.0f);
        DAF_ASSERT_EQUAL(approx(knob.value, 2.0f, 0.0f), true, "past half a step lands on the next");
        knob.release();
    }
    return 0;
}

static int testKnobReset()
{
    {
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 1.0f), 0.8f, 0.25f);
        knob.moveTo(100.0f, 100.0f);
        knob.press();
        knob.release();
        DAF_ASSERT_EQUAL(knob.everReset, false, "one click is not a reset");
        knob.press();
        DAF_ASSERT_EQUAL(knob.last.reset && knob.last.changed, true, "a double-click resets");
        DAF_ASSERT_EQUAL(approx(knob.value, 0.25f, 0.0f), true, "to the default");
        knob.moveTo(100.0f, 60.0f);
        DAF_ASSERT_EQUAL(approx(knob.value, 0.25f, 0.0f), true, "and the rest of that press drags nothing");
        knob.release();
    }
    {
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 1.0f), 0.8f, 0.25f);
        knob.moveTo(100.0f, 100.0f);
        gui.key(ImGuiMod_Alt, true);
        knob.press();
        DAF_ASSERT_EQUAL(knob.last.reset && knob.last.changed, true, "an Alt-click resets");
        DAF_ASSERT_EQUAL(approx(knob.value, 0.25f, 0.0f), true, "to the default");
        knob.moveTo(100.0f, 60.0f);
        DAF_ASSERT_EQUAL(knob.last.dragging || !approx(knob.value, 0.25f, 0.0f), false,
                         "an Alt-click does not drag");
        knob.release();
        gui.key(ImGuiMod_Alt, false);
    }
    for (const bool withDrag : { true, false })
    {
        Harness gui;
        gui.withDrag = withDrag;
        KnobRig knob(gui, dw::Range(0.0f, 1.0f), 0.8f, 0.25f);
        knob.moveTo(100.0f, 100.0f);
        gui.key(ImGuiMod_Alt, true);
        knob.press();
        gui.key(ImGuiMod_Alt, false);
        gui.wheel(1.0f);
        knob.step();
        DAF_ASSERT_EQUAL(approx(knob.value, 0.25f, 0.0f), true, "the wheel does not turn a knob a reset still holds");
        knob.release();
        gui.wheel(1.0f);
        knob.step();
        DAF_ASSERT_EQUAL(knob.value > 0.25f, true, "and turns it once the reset lets go");
    }
    {
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 1.0f), 0.25f, 0.25f);
        knob.moveTo(100.0f, 100.0f);
        gui.key(ImGuiMod_Alt, true);
        knob.press();
        DAF_ASSERT_EQUAL(knob.last.reset, true, "a reset at the default still says so");
        DAF_ASSERT_EQUAL(knob.last.changed, false, "and that nothing moved");
        knob.release();
        gui.key(ImGuiMod_Alt, false);
    }
    {
        // Alt with Shift is not the reset click: it is a fine drag.
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 1.0f), 0.5f, 0.25f);
        knob.moveTo(100.0f, 100.0f);
        gui.key(ImGuiMod_Alt, true);
        gui.key(ImGuiMod_Shift, true);
        knob.press();
        knob.moveTo(100.0f, 86.0f);
        DAF_ASSERT_EQUAL(knob.everReset, false, "Alt with another modifier is no reset");
        DAF_ASSERT_EQUAL(approx(knob.value, 0.525f), true, "it drags fine");
        knob.release();
    }
    return 0;
}

static int testKnobQueuedClicks()
{
    for (const float interval : { 1.0f / 60.0f, 0.125f, 0.160f, 0.200f })
    {
        Harness gui;
        ImGui::GetIO().DeltaTime = interval;
        KnobRig knob(gui, dw::Range(0.0f, 1.0f), 0.8f, 0.25f);
        knob.moveTo(100.0f, 100.0f);
        for (const bool down : { true, false, true, false })
            gui.button(ImGuiMouseButton_Left, down);

        int resets = 0;
        for (int frame = 0; frame < 5; ++frame)
        {
            knob.step();
            if (knob.last.reset)
                ++resets;
        }
        DAF_ASSERT_EQUAL(resets, 1, "two clicks queued before one frame reset exactly once");
        DAF_ASSERT_EQUAL(approx(knob.value, 0.25f, 0.0f), true, "the reset reaches the default even with slow frames");
    }
    // Only a stall between the two presses counts toward their time gap.
    for (const bool stallBeforeFirstPress : { false, true })
    {
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 1.0f), 0.8f, 0.25f);
        ImGuiIO& io = ImGui::GetIO();
        knob.moveTo(100.0f, 100.0f);
        io.DeltaTime = stallBeforeFirstPress ? 0.500f : 0.016f;
        knob.press();
        io.DeltaTime = 0.016f;
        knob.release();
        io.DeltaTime = stallBeforeFirstPress ? 0.016f : 0.500f;
        knob.press();
        DAF_ASSERT_EQUAL(knob.last.reset, stallBeforeFirstPress, "only presses 32 ms apart reset the knob");
        DAF_ASSERT_EQUAL(approx(knob.value, stallBeforeFirstPress ? 0.25f : 0.8f), true,
                         "a 516 ms gap leaves the value unchanged");
        knob.release();
    }
    // Both clicks arrive while drawing is stalled. Only the button timestamps
    // distinguish a double-click from two independent clicks at the same place.
    struct Pair { ImU32 gapMs; float distance; bool resets; };
    const Pair pairs[] = { { 299, 5.0f, true }, { 300, 0.0f, false }, { 450, 0.0f, false }, { 100, 7.0f, false } };
    for (const Pair& pair : pairs)
    {
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 1.0f), 0.8f, 0.25f);
        ImGuiIO& io = ImGui::GetIO();
        io.MouseDoubleClickTime = 0.3f;
        io.MouseDoubleClickMaxDist = 6.0f;
        knob.moveTo(100.0f, 100.0f);
        io.AddMouseButtonEventWithTime(ImGuiMouseButton_Left, true, 1000);
        io.AddMouseButtonEventWithTime(ImGuiMouseButton_Left, false, 1050);
        gui.move(100.0f + pair.distance, 100.0f);
        io.AddMouseButtonEventWithTime(ImGuiMouseButton_Left, true, 1000 + pair.gapMs);
        io.AddMouseButtonEventWithTime(ImGuiMouseButton_Left, false, 1050 + pair.gapMs);
        for (int frame = 0; frame < 5; ++frame)
            knob.step();
        DAF_ASSERT_EQUAL(knob.everReset, pair.resets, "queued clicks respect the time and distance limits");
        DAF_ASSERT_EQUAL(approx(knob.value, pair.resets ? 0.25f : 0.8f), true, "only a valid pair changes the knob");
    }
    {
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 1.0f), 0.8f, 0.25f);
        ImGui::GetIO().DeltaTime = 0.200f;
        knob.moveTo(100.0f, 100.0f);
        knob.press();
        knob.step();
        knob.release();
        knob.press();
        DAF_ASSERT_EQUAL(knob.everReset, false, "without timestamps a long first press keeps the clicks separate");
        knob.moveTo(100.0f, 86.0f);
        DAF_ASSERT_EQUAL(approx(knob.value, 0.9f), true, "the second press still drags normally");
        knob.release();
    }
    return 0;
}

static int testKnobRightClickAndWheel()
{
    {
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 1.0f), 0.5f, 0.25f);
        knob.moveTo(100.0f, 100.0f);
        gui.button(ImGuiMouseButton_Right, true);
        knob.step();
        DAF_ASSERT_EQUAL(knob.everRight, false, "the menu waits for the release");
        gui.button(ImGuiMouseButton_Right, false);
        knob.step();
        DAF_ASSERT_EQUAL(knob.last.rightClicked, true, "a right-click is reported");
        DAF_ASSERT_EQUAL(knob.everChanged, false, "and changes nothing");

        knob.moveTo(300.0f, 300.0f);
        gui.button(ImGuiMouseButton_Right, true);
        knob.step();
        gui.button(ImGuiMouseButton_Right, false);
        knob.step();
        DAF_ASSERT_EQUAL(knob.last.rightClicked, false, "not off the knob");
    }
    {
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 3.0f).withInterval(1.0f), 1.0f, 0.0f);
        knob.moveTo(100.0f, 100.0f);
        gui.wheel(1.0f);
        knob.step();
        DAF_ASSERT_EQUAL(approx(knob.value, 2.0f, 0.0f), true, "a notch smaller than a step still moves one");
        gui.wheel(-1.0f);
        knob.step();
        gui.wheel(-1.0f);
        knob.step();
        DAF_ASSERT_EQUAL(approx(knob.value, 0.0f, 0.0f), true, "down as well");
        gui.wheel(-1.0f);
        knob.step();
        DAF_ASSERT_EQUAL(approx(knob.value, 0.0f, 0.0f), true, "and not past the end");
    }
    {
        // A reversed table: up the travel is down the value.
        static const float anchors[] = { 0.5f, 1.0f, 2.0f, 4.0f, 8.0f };
        Harness gui;
        KnobRig knob(gui, dw::Range::withAnchors(anchors, 5, true), 2.0f, 2.0f);
        knob.moveTo(100.0f, 100.0f);
        gui.wheel(1.0f);
        knob.step();
        DAF_ASSERT_EQUAL(knob.value < 2.0f, true, "the wheel follows the travel, not the value");
    }
    {
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 1.0f), 0.5f, 0.25f);
        knob.moveTo(100.0f, 100.0f);
        gui.wheel(1.0f);
        knob.step();
        DAF_ASSERT_EQUAL(approx(knob.value, 0.52f), true, "a continuous knob moves by its wheel step");
    }
    {
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 5.0f).withInterval(1.0f), 1.0f, 0.0f);
        knob.moveTo(100.0f, 100.0f);
        gui.wheel(2.0f);
        knob.step();
        DAF_ASSERT_EQUAL(approx(knob.value, 3.0f, 0.0f), true, "two notches at once move two steps");
    }
   #if defined(__APPLE__) || defined(__EMSCRIPTEN__)
    {
        // Each part can be a whole notch there, and leaves nothing behind for the next one.
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 5.0f).withInterval(1.0f), 3.0f, 0.0f);
        knob.moveTo(100.0f, 100.0f);
        gui.wheel(0.1f);
        knob.step();
        DAF_ASSERT_EQUAL(approx(knob.value, 4.0f, 0.0f), true, "a slow notch moves one step");
        gui.wheel(-1.2f);
        knob.step();
        DAF_ASSERT_EQUAL(approx(knob.value, 3.0f, 0.0f), true, "and a faster one the other way takes it back");
    }
   #else
    {
        // A high-resolution wheel sends a notch in parts.
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 5.0f).withInterval(1.0f), 1.0f, 0.0f);
        knob.moveTo(100.0f, 100.0f);
        const auto turn = [&](const float part, const int parts) {
            for (int i = 0; i < parts; ++i)
            {
                gui.wheel(part);
                knob.step();
            }
        };
        turn(0.125f, 7);
        DAF_ASSERT_EQUAL(approx(knob.value, 1.0f, 0.0f), true, "a part of a notch does not turn a stepped knob");
        turn(0.125f, 1);
        DAF_ASSERT_EQUAL(approx(knob.value, 2.0f, 0.0f), true, "a notch in parts moves one step");
        turn(0.125f, 16);
        DAF_ASSERT_EQUAL(approx(knob.value, 4.0f, 0.0f), true, "and two notches move two");
        turn(0.125f, 4);
        turn(-0.125f, 8);
        DAF_ASSERT_EQUAL(approx(knob.value, 3.0f, 0.0f), true, "a notch the other way starts anew");
        turn(-0.6f, 5);
        DAF_ASSERT_EQUAL(approx(knob.value, 0.0f, 0.0f), true, "parts that make three notches move three steps");
        turn(0.5f, 1);
        turn(1.0f, 1);
        DAF_ASSERT_EQUAL(approx(knob.value, 1.0f, 0.0f), true, "a whole notch after a part moves one step");
        turn(0.5f, 1);
        DAF_ASSERT_EQUAL(approx(knob.value, 2.0f, 0.0f), true, "and leaves the part for the next notch");
        turn(2.5f, 1);
        turn(0.5f, 1);
        DAF_ASSERT_EQUAL(approx(knob.value, 5.0f, 0.0f), true, "what one frame has beyond two notches counts as well");
    }
    // Where a notch travels nearly a step or a little more, the parts still move a step for each notch.
    for (const float top : { 30.0f, 40.0f, 50.0f, 60.0f })
    {
        for (const float part : { 0.375f, 0.6f, 0.75f, 0.95f, 1.5f, 1.9f })
        {
            Harness gui;
            KnobRig knob(gui, dw::Range(0.0f, top).withInterval(1.0f), 0.0f, 0.0f);
            knob.moveTo(100.0f, 100.0f);
            float turned = 0.0f;
            for (; turned < 12.0f; turned += part)
            {
                gui.wheel(part);
                knob.step();
            }
            const float least = std::floor(turned + 0.001f);
            const float most = turned * std::max(1.0f, top * 0.02f) + 0.001f;
            DAF_ASSERT_EQUAL(knob.value >= least && knob.value <= most, true, "no part of a notch is lost or counts twice");
        }
    }
    // The same where the travel is not even: the knob ends on the last step that the wheel has reached.
    for (const float part : { 0.6f, 1.5f, -0.6f, -1.5f })
    {
        const dw::Range range = dw::Range(0.0f, 1000.0f, 0.25f).withInterval(1.0f);
        const float from = part > 0.0f ? 20.0f : 500.0f;
        Harness gui;
        KnobRig knob(gui, range, from, 0.0f);
        knob.moveTo(100.0f, 100.0f);
        float turned = 0.0f;
        for (; std::fabs(turned) < 18.0f; turned += part)
        {
            gui.wheel(part);
            knob.step();
        }
        const float reached = range.fromNorm(range.toNorm(from) + turned * 0.02f);
        const float missing = part > 0.0f ? reached - knob.value : knob.value - reached;
        DAF_ASSERT_EQUAL(missing > -0.01f && missing < 1.01f, true, "the parts follow the law of the range");
    }
    {
        // What the wheel turns past the end is gone.
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 100.0f).withInterval(1.0f), 93.0f, 0.0f);
        knob.moveTo(100.0f, 100.0f);
        gui.wheel(5.5f);
        knob.step();
        DAF_ASSERT_EQUAL(approx(knob.value, 100.0f, 0.0f), true, "the wheel takes the knob to its end");
        knob.value = 50.0f;
        gui.wheel(0.5f);
        knob.step();
        DAF_ASSERT_EQUAL(approx(knob.value, 51.0f, 0.0f), true, "and leaves nothing for the next notch");
    }
    {
        // Whole notches of the same knob each move the nearest number of steps.
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 70.0f).withInterval(1.0f), 0.0f, 0.0f);
        knob.moveTo(100.0f, 100.0f);
        for (int i = 0; i < 3; ++i)
        {
            gui.wheel(1.0f);
            knob.step();
        }
        DAF_ASSERT_EQUAL(approx(knob.value, 3.0f, 0.0f), true, "whole notches leave nothing behind");
    }
    {
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 1.0f), 0.5f, 0.25f);
        knob.moveTo(100.0f, 100.0f);
        gui.wheel(0.5f);
        knob.step();
        DAF_ASSERT_EQUAL(approx(knob.value, 0.51f), true, "a continuous knob follows each part");
    }
   #endif
    {
        Harness gui;
        KnobRig knob(gui, dw::Range(0.0f, 1.0f), 0.5f, 0.25f);
        knob.moveTo(100.0f, 100.0f);
        knob.press();
        knob.moveTo(100.0f, 86.0f);
        DAF_ASSERT_EQUAL(approx(knob.value, 0.6f), true, "dragged to 0.6");
        gui.wheel(1.0f);
        knob.step();
        DAF_ASSERT_EQUAL(approx(knob.value, 0.62f), true, "a notch while held turns it");
        knob.step();
        DAF_ASSERT_EQUAL(approx(knob.value, 0.62f), true, "and the drag does not take it back");
        knob.moveTo(100.0f, 72.0f);
        DAF_ASSERT_EQUAL(approx(knob.value, 0.72f), true, "the drag goes on from where the wheel left it");
        knob.release();
    }
    return 0;
}

// The two ways a press can leave a control: dragged onto another control drawn later in the
// frame, or released over it after a right-press elsewhere. Neither is a click on the second.
static int testClicksNeedTheirPress()
{
    Harness gui;
    float faderValue = 0.0f;
    float knobValue = 0.5f;
    dw::ButtonResult button, plate;
    dw::PillResult pill;
    dw::ButtonBankResult bank;
    dw::KnobResult knob;
    bool anyClick = false;
    bool anyRight = false;
    static const char* const labels[] = { "A", "B", "C" };

    const auto draw = [&](dw::Context& ctx) {
        knob = dw::knob(ctx, "##knob", ImVec2(300.0f, 100.0f), 20.0f, knobValue, dw::Range(0.0f, 1.0f), 0.5f);
        const dw::FaderResult f = dw::fader(ctx, "##fader", ImVec2(50.0f, 50.0f), ImVec2(90.0f, 350.0f), faderValue,
                                            dw::Range(-90.0f, 6.0f), 0.0f);
        if (f.changed)
            faderValue = f.value;
        button = dw::textButton(ctx, "##arm", ImVec2(100.0f, 100.0f), ImVec2(160.0f, 120.0f), "ARM", false);
        plate = dw::togglePlate(ctx, "##hp", ImVec2(100.0f, 130.0f), ImVec2(160.0f, 150.0f), "HP", false);
        pill = dw::modulePill(ctx, "##pill", ImVec2(100.0f, 160.0f), ImVec2(220.0f, 180.0f), "COMP", false, 0);
        dw::ButtonBankStyle style;
        style.orientation = dw::BankOrientation::horizontal;
        style.labelSide = dw::BankLabelSide::inside;
        bank = dw::buttonBank(ctx, "##bank", ImVec2(100.0f, 200.0f), ImVec2(220.0f, 220.0f), labels, 3, 0, style);
        anyClick = anyClick || button.clicked || plate.clicked || pill.toggled || pill.labelClicked
                || bank.clicked >= 0;
        anyRight = anyRight || button.rightClicked || plate.rightClicked || pill.rightClicked;
    };

    const ImVec2 targets[] = { ImVec2(130.0f, 110.0f), ImVec2(130.0f, 140.0f), ImVec2(110.0f, 170.0f),
                               ImVec2(180.0f, 170.0f), ImVec2(160.0f, 210.0f) };
    for (const ImVec2 target : targets)
    {
        anyClick = false;
        gui.move(70.0f, 200.0f);
        gui.frames(2, draw);
        gui.button(ImGuiMouseButton_Left, true);
        gui.frame(draw);
        gui.move(target.x, target.y);
        gui.frames(2, draw);
        gui.button(ImGuiMouseButton_Left, false);
        gui.frames(2, draw);
        DAF_ASSERT_EQUAL(anyClick, false, "a fader press released over a control does not click it");
    }
    for (const ImVec2 target : targets)
    {
        anyRight = false;
        gui.move(300.0f, 100.0f);
        gui.frames(2, draw);
        gui.button(ImGuiMouseButton_Right, true);
        gui.frame(draw);
        gui.move(target.x, target.y);
        gui.frames(2, draw);
        gui.button(ImGuiMouseButton_Right, false);
        gui.frames(2, draw);
        DAF_ASSERT_EQUAL(anyRight, false, "a right-press on a knob released over a control is not its right-click");
    }
    {
        bool knobRight = false;
        gui.move(130.0f, 140.0f);
        gui.frames(2, draw);
        gui.button(ImGuiMouseButton_Right, true);
        gui.frame(draw);
        gui.move(300.0f, 100.0f);
        gui.frame(draw);
        knobRight = knob.rightClicked;
        gui.button(ImGuiMouseButton_Right, false);
        gui.frame(draw);
        knobRight = knobRight || knob.rightClicked;
        DAF_ASSERT_EQUAL(knobRight, false, "nor the other way round");
    }
    {
        anyClick = false;
        gui.move(110.0f, 170.0f);
        gui.frames(2, draw);
        gui.button(ImGuiMouseButton_Left, true);
        gui.frame(draw);
        gui.move(180.0f, 170.0f);
        gui.frame(draw);
        gui.button(ImGuiMouseButton_Left, false);
        gui.frame(draw);
        DAF_ASSERT_EQUAL(anyClick, false, "a press on the pill's LED released on its label clicks neither");
    }

    // Each still takes a click of its own.
    struct Target { ImVec2 at; int which; };
    const Target own[] = { { targets[0], 0 }, { targets[1], 1 }, { targets[2], 2 }, { targets[3], 3 },
                           { targets[4], 4 } };
    for (const Target& t : own)
    {
        bool hit = false;
        gui.move(t.at.x, t.at.y);
        gui.frames(2, draw);
        gui.button(ImGuiMouseButton_Left, true);
        gui.frame(draw);
        gui.button(ImGuiMouseButton_Left, false);
        gui.frame(draw);
        switch (t.which)
        {
        case 0: hit = button.clicked; break;
        case 1: hit = plate.clicked; break;
        case 2: hit = pill.toggled; break;
        case 3: hit = pill.labelClicked; break;
        default: hit = bank.clicked == 1; break;
        }
        DAF_ASSERT_EQUAL(hit, true, "a click on a control is still its click");
        gui.frames(20, draw); // past the double-click time, so the next press is a click of its own
    }
    for (int i = 0; i < 3; ++i)
    {
        bool hit = false;
        gui.move(targets[i].x, targets[i].y);
        gui.frames(2, draw);
        gui.button(ImGuiMouseButton_Right, true);
        gui.frame(draw);
        gui.button(ImGuiMouseButton_Right, false);
        gui.frame(draw);
        hit = i == 0 ? button.rightClicked : (i == 1 ? plate.rightClicked : pill.rightClicked);
        DAF_ASSERT_EQUAL(hit, true, "and a right-click of its own");
    }
    {
        int clicks = 0;
        gui.move(targets[0].x, targets[0].y);
        gui.frames(20, draw);
        for (int i = 0; i < 2; ++i)
        {
            gui.button(ImGuiMouseButton_Left, true);
            gui.frame(draw);
            gui.button(ImGuiMouseButton_Left, false);
            gui.frame(draw);
            clicks += button.clicked ? 1 : 0;
        }
        DAF_ASSERT_EQUAL(clicks, 2, "two quick clicks on a button are two clicks");
    }
    return 0;
}

// A right-click belongs to the control the right press landed on: not to one drawn in its
// place while the button was down, and not to one a press beside it was dragged onto.
static int testRightClickNeedsItsPress()
{
    Harness gui;
    bool swapped = false;
    dw::ButtonResult first, second;
    const auto draw = [&](dw::Context& ctx) {
        first = second = dw::ButtonResult();
        if (swapped)
            second = dw::textButton(ctx, "##second", ImVec2(100.0f, 100.0f), ImVec2(160.0f, 120.0f), "B", false);
        else
            first = dw::textButton(ctx, "##first", ImVec2(100.0f, 100.0f), ImVec2(160.0f, 120.0f), "A", false);
    };

    gui.move(130.0f, 110.0f);
    gui.frames(2, draw);
    gui.button(ImGuiMouseButton_Right, true);
    gui.frame(draw);
    swapped = true;
    gui.frames(2, draw);
    gui.button(ImGuiMouseButton_Right, false);
    gui.frame(draw);
    DAF_ASSERT_EQUAL(second.rightClicked, false, "a control drawn in the pressed one's place takes no right-click");

    gui.frames(20, draw);
    gui.button(ImGuiMouseButton_Right, true);
    gui.frame(draw);
    gui.button(ImGuiMouseButton_Right, false);
    gui.frame(draw);
    DAF_ASSERT_EQUAL(second.rightClicked, true, "it takes a right-click of its own");

    gui.move(300.0f, 300.0f);
    gui.frames(20, draw);
    gui.button(ImGuiMouseButton_Right, true);
    gui.frame(draw);
    gui.move(130.0f, 110.0f);
    gui.frames(2, draw);
    gui.button(ImGuiMouseButton_Right, false);
    gui.frame(draw);
    DAF_ASSERT_EQUAL(second.rightClicked, false, "a right press beside it, let go over it, is not its right-click");
    return 0;
}

// A drag whose control stops being drawn while it is held, under a page that turned, ends
// when Dear ImGui lets go of the control a frame later, so a view that redraws while a drag
// is live goes idle again.
static int testDragEndsUndrawn()
{
    Harness gui;
    bool drawFader = true;
    float value = 0.0f;
    const auto draw = [&](dw::Context& ctx) {
        if (drawFader)
        {
            const dw::FaderResult r = dw::fader(ctx, "##fader", ImVec2(50.0f, 50.0f), ImVec2(90.0f, 350.0f), value,
                                                dw::Range(-90.0f, 6.0f), 0.0f);
            if (r.changed)
                value = r.value;
        }
        dw::drawDragBubble(ctx);
    };
    gui.move(70.0f, 200.0f);
    gui.frames(2, draw);
    gui.button(ImGuiMouseButton_Left, true);
    gui.frame(draw);
    DAF_ASSERT_EQUAL(gui.drag.active != 0, true, "a press starts a drag");
    drawFader = false;
    gui.frames(2, draw);
    DAF_ASSERT_EQUAL(gui.drag.active, (ImGuiID) 0, "the drag ends with its control gone, the button still down");
    gui.button(ImGuiMouseButton_Left, false);
    gui.frames(2, draw);
    DAF_ASSERT_EQUAL(gui.drag.active, (ImGuiID) 0, "and stays ended after the release");

    drawFader = true;
    gui.frames(20, draw); // past the double-click time, so the next press is a drag and not a reset
    gui.button(ImGuiMouseButton_Left, true);
    gui.frame(draw);
    gui.frames(3, draw);
    DAF_ASSERT_EQUAL(gui.drag.active != 0 && !gui.drag.resetOnly, true, "a drag still held stays live");
    gui.button(ImGuiMouseButton_Left, false);
    gui.frame(draw);
    return 0;
}

// Dear ImGui's macOS behaviour turns a Ctrl+click into a right-click before the kit sees it,
// so a one-button trackpad reaches the menu, and Cmd, which it reports as Ctrl, drags fine.
static int testMacCtrlClick()
{
    {
        Harness gui;
        ImGui::GetIO().ConfigMacOSXBehaviors = true;
        KnobRig knob(gui, dw::Range(0.0f, 1.0f), 0.5f, 0.25f);
        knob.moveTo(100.0f, 100.0f);
        knob.step();
        // The physical Ctrl key, which the framework reports as Ctrl.
        gui.key(ImGuiMod_Ctrl, true);
        knob.press();
        DAF_ASSERT_EQUAL(knob.last.dragging, false, "a Ctrl+press does not start a drag");
        knob.moveTo(100.0f, 86.0f);
        knob.release();
        DAF_ASSERT_EQUAL(knob.everRight, true, "it is the knob's right-click");
        DAF_ASSERT_EQUAL(knob.everChanged, false, "and turns nothing");
        gui.key(ImGuiMod_Ctrl, false);
        knob.step();
    }
    {
        Harness gui;
        ImGui::GetIO().ConfigMacOSXBehaviors = true;
        KnobRig knob(gui, dw::Range(0.0f, 1.0f), 0.5f, 0.25f);
        knob.moveTo(100.0f, 100.0f);
        knob.step();
        gui.key(ImGuiMod_Super, true);
        knob.press();
        knob.moveTo(100.0f, 86.0f);
        DAF_ASSERT_EQUAL(approx(knob.value, 0.525f), true, "Cmd drags fine");
        knob.release();
        gui.key(ImGuiMod_Super, false);
        knob.step();
    }
    return 0;
}

// --------------------------------------------------------------------------------------------------------------------
// fader

namespace
{
// A fader whose track runs from y 68 to 332 (inset 18 from 50..350), 264 px of travel.
// ImGui floors pointer positions to whole pixels, so the moves below are whole pixels.
struct FaderRig
{
    Harness& gui;
    dw::Range range;
    float value;
    float defaultValue;
    dw::FaderResult last;
    bool everChanged = false;

    FaderRig(Harness& harness, const dw::Range& r, const float v, const float d)
        : gui(harness), range(r), value(v), defaultValue(d) {}

    void step()
    {
        gui.frame([this](dw::Context& ctx) {
            last = dw::fader(ctx, "##fader", ImVec2(50.0f, 50.0f), ImVec2(90.0f, 350.0f), value, range,
                             defaultValue);
            if (last.changed)
                value = last.value;
            everChanged = everChanged || last.changed;
        });
    }

    void press() { gui.button(ImGuiMouseButton_Left, true); step(); }
    void release() { gui.button(ImGuiMouseButton_Left, false); step(); }
    void moveTo(const float y) { gui.move(70.0f, y); step(); }
};
}

static int testFader()
{
    {
        Harness gui;
        FaderRig fader(gui, dw::Range(0.0f, 1.0f), 0.2f, 0.75f);
        fader.moveTo(200.0f);
        // ImGui finds the hovered window from the frame before, and a new context has none.
        fader.step();
        DAF_ASSERT_EQUAL(fader.last.hovered, true, "the fader reports hover");
        fader.press();
        DAF_ASSERT_EQUAL(approx(fader.value, 0.5f), true, "a press puts the cap under the pointer");
        fader.moveTo(134.0f);
        DAF_ASSERT_EQUAL(approx(fader.value, 0.75f), true, "and it follows the pointer");
        fader.release();
    }
    {
        Harness gui;
        FaderRig fader(gui, dw::Range(0.0f, 1.0f), 0.2f, 0.75f);
        fader.moveTo(200.0f);
        gui.key(ImGuiMod_Shift, true);
        fader.press();
        DAF_ASSERT_EQUAL(approx(fader.value, 0.2f, 0.0f), true, "a fine press leaves the cap where it is");
        fader.moveTo(134.0f);
        DAF_ASSERT_EQUAL(approx(fader.value, 0.2625f), true, "and moves it a quarter as far as the pointer");
        // ImGui holds a pointer move queued after a key change back to the next frame.
        gui.key(ImGuiMod_Shift, false);
        fader.step();
        fader.moveTo(68.0f);
        DAF_ASSERT_EQUAL(approx(fader.value, 0.5125f), true,
                         "letting go of the modifier keeps it relative, at full rate, with no jump");
        fader.release();
    }
    {
        Harness gui;
        FaderRig fader(gui, dw::Range(0.0f, 1.0f), 0.2f, 0.75f);
        fader.moveTo(200.0f);
        fader.press();
        gui.key(ImGuiMod_Ctrl, true);
        fader.step();
        DAF_ASSERT_EQUAL(approx(fader.value, 0.5f), true, "going fine part way does not jump");
        fader.moveTo(134.0f);
        DAF_ASSERT_EQUAL(approx(fader.value, 0.5625f), true, "Ctrl drags fine from where the cap is");
        gui.key(ImGuiMod_Ctrl, false);
        fader.release();
    }
    {
        Harness gui;
        FaderRig fader(gui, dw::Range(0.0f, 1.0f), 0.2f, 0.75f);
        fader.moveTo(100.0f);
        gui.key(ImGuiMod_Alt, true);
        fader.press();
        DAF_ASSERT_EQUAL(fader.last.reset && approx(fader.value, 0.75f, 0.0f), true,
                         "an Alt-click resets instead of jumping to the pointer");
        fader.moveTo(300.0f);
        DAF_ASSERT_EQUAL(approx(fader.value, 0.75f, 0.0f) && !fader.last.dragging, true,
                         "and drags nothing after");
        fader.release();
        gui.key(ImGuiMod_Alt, false);
    }
    {
        Harness gui;
        FaderRig fader(gui, dw::Range(0.0f, 1.0f), 0.2f, 0.75f);
        fader.moveTo(200.0f);
        fader.press();
        fader.release();
        fader.press();
        DAF_ASSERT_EQUAL(fader.last.reset && approx(fader.value, 0.75f, 0.0f), true, "a double-click resets");
        fader.release();

        gui.button(ImGuiMouseButton_Right, true);
        fader.step();
        gui.button(ImGuiMouseButton_Right, false);
        fader.step();
        DAF_ASSERT_EQUAL(fader.last.rightClicked, true, "a right-click is reported");
    }
    {
        Harness gui;
        FaderRig fader(gui, dw::Range(-100.0f, 12.0f).withInterval(0.1f), 0.0f, 0.0f);
        fader.moveTo(199.0f);
        fader.step();
        fader.press();
        // 133 of 264 px up a 112 dB track is -43.5758 dB.
        DAF_ASSERT_EQUAL(fader.last.changed, true, "a press on a stepped fader moves it");
        DAF_ASSERT_EQUAL(approx(fader.value, -43.6f, 1.0e-4f), true, "to the step nearest the pointer");
        DAF_ASSERT_EQUAL(fader.value == fader.range.snap(fader.value), true, "exactly on the grid");
        fader.release();
    }
    return 0;
}

// A view with no DragState: a fader still follows the pointer and a knob still takes the
// wheel, as they did before the gestures needed one.
static int testWithoutDragState()
{
    {
        Harness gui;
        gui.withDrag = false;
        float value = 0.2f;
        dw::FaderResult last;
        dw::FaderStyle style;
        style.bubble = false;
        const auto draw = [&](dw::Context& ctx) {
            last = dw::fader(ctx, "##fader", ImVec2(50.0f, 50.0f), ImVec2(90.0f, 350.0f), value, dw::Range(0.0f, 1.0f),
                             0.75f, style);
            if (last.changed)
                value = last.value;
            dw::drawDragBubble(ctx);
        };
        gui.move(70.0f, 200.0f);
        gui.frames(2, draw);
        gui.button(ImGuiMouseButton_Left, true);
        gui.frame(draw);
        DAF_ASSERT_EQUAL(approx(value, 0.5f) && last.dragging, true, "a press puts the cap under the pointer");
        gui.move(70.0f, 134.0f);
        gui.frame(draw);
        DAF_ASSERT_EQUAL(approx(value, 0.75f), true, "and it follows the pointer");
        gui.button(ImGuiMouseButton_Left, false);
        gui.frame(draw);
        DAF_ASSERT_EQUAL(last.dragging, false, "until the release");

        gui.move(70.0f, 200.0f);
        gui.frames(20, draw);
        gui.button(ImGuiMouseButton_Left, true);
        gui.frame(draw);
        gui.button(ImGuiMouseButton_Left, false);
        gui.frame(draw);
        gui.button(ImGuiMouseButton_Left, true);
        gui.frame(draw);
        DAF_ASSERT_EQUAL(last.reset && approx(value, 0.75f, 0.0f), true, "a double-click resets");
        gui.move(70.0f, 300.0f);
        gui.frames(2, draw);
        DAF_ASSERT_EQUAL(approx(value, 0.75f, 0.0f) && !last.dragging, true,
                         "and the rest of that press leaves the default");
        gui.button(ImGuiMouseButton_Left, false);
        gui.frame(draw);

        value = 0.2f;
        gui.frames(20, draw);
        gui.key(ImGuiMod_Alt, true);
        gui.button(ImGuiMouseButton_Left, true);
        gui.frame(draw);
        DAF_ASSERT_EQUAL(last.reset && approx(value, 0.75f, 0.0f), true, "an Alt-click resets");
        gui.key(ImGuiMod_Alt, false);
        gui.move(70.0f, 120.0f);
        gui.frames(2, draw);
        DAF_ASSERT_EQUAL(approx(value, 0.75f, 0.0f) && !last.dragging, true,
                         "and owns its press after Alt goes up");
        gui.button(ImGuiMouseButton_Left, false);
        gui.frame(draw);

        gui.frames(20, draw);
        gui.move(70.0f, 200.0f);
        gui.frame(draw);
        gui.button(ImGuiMouseButton_Left, true);
        gui.frame(draw);
        DAF_ASSERT_EQUAL(approx(value, 0.5f) && last.dragging, true, "a plain press after a reset follows again");
        gui.button(ImGuiMouseButton_Left, false);
        gui.frame(draw);
    }
    {
        Harness gui;
        gui.withDrag = false;
        KnobRig knob(gui, dw::Range(0.0f, 1.0f), 0.5f, 0.25f);
        knob.moveTo(100.0f, 100.0f);
        knob.press();
        knob.moveTo(100.0f, 86.0f);
        knob.release();
        gui.wheel(1.0f);
        knob.step();
        DAF_ASSERT_EQUAL(approx(knob.value, 0.52f), true, "a knob takes the wheel");
    }
    return 0;
}

// --------------------------------------------------------------------------------------------------------------------
// valueEntry

static bool parseDecibels(const char* const text, float& value, void*)
{
    if (std::strncmp(text, "-INF", 4) == 0 || std::strncmp(text, "-inf", 4) == 0)
    {
        value = -100.0f;
        return true;
    }
    char* end = nullptr;
    const float parsed = std::strtof(text, &end);
    if (end == text)
        return false;
    value = parsed;
    return true;
}

static bool parseAnything(const char* const text, float& value, void*)
{
    value = std::strtof(text, nullptr);
    return true;
}

static void formatDecibelsForEntry(const float value, char* const out, const std::size_t size, void*)
{
    std::snprintf(out, size, "%.1f", (double) value);
}

namespace
{
struct EntryRig
{
    Harness& gui;
    dw::ValueCodec codec;
    float value;
    const char* readout = "-3.0";
    bool drawn = true;
    dw::ValueEntryResult last;

    EntryRig(Harness& harness, const float v) : gui(harness), value(v)
    {
        codec.parse = parseDecibels;
        codec.format = formatDecibelsForEntry;
    }

    void step()
    {
        gui.frame([this](dw::Context& ctx) {
            last = dw::ValueEntryResult();
            if (!drawn)
                return;
            last = dw::valueEntry(ctx, "##readout", ImVec2(40.0f, 40.0f), ImVec2(120.0f, 60.0f), value, readout,
                                  codec);
            if (last.changed)
                value = last.value;
        });
    }

    void click()
    {
        gui.move(80.0f, 50.0f);
        step();
        gui.button(ImGuiMouseButton_Left, true);
        step();
        gui.button(ImGuiMouseButton_Left, false);
        step();
    }

    void tap(const ImGuiKey which)
    {
        gui.key(which, true);
        step();
        gui.key(which, false);
        step();
    }
};
}

static int testValueEntry()
{
    {
        // A readout too wide for its box: drawn whole past its edges, or fitted inside.
        Harness gui;
        const ImVec2 tl(100.0f, 100.0f);
        const ImVec2 br(130.0f, 116.0f);
        dw::ValueEntryStyle style;
        const auto draw = [&](dw::Context& ctx) {
            dw::valueEntry(ctx, "##wide", tl, br, -12.5f, "-12.5 dB", dw::ValueCodec(), style);
        };
        gui.frame(draw);
        DAF_ASSERT_EQUAL(gui.allInside(tl, br, 0.5f), false, "at its size the readout runs past its box");
        style.minFit = 0.5f;
        gui.frame(draw);
        DAF_ASSERT_EQUAL(gui.allInside(tl, br, 0.5f), true, "with room to shrink it fits");
    }
    {
        Harness gui;
        EntryRig entry(gui, -3.0f);
        entry.click();
        DAF_ASSERT_EQUAL(entry.last.editing, true, "a click opens the field");
        entry.step();
        DAF_ASSERT_EQUAL(gui.textFieldOpen && !gui.shortcuts, true, "an open field holds the shortcuts back");
        DAF_ASSERT_EQUAL(std::strcmp(gui.entry.text, "-3.0"), 0, "it opens holding the readout");
        // SetKeyboardFocusHere() lands on the frame after it is asked for.
        entry.step();
        DAF_ASSERT_EQUAL(ImGui::GetActiveID() != 0 && entry.last.editing, true, "with the keyboard");
        gui.type("-6.5");
        entry.step();
        entry.tap(ImGuiKey_Enter);
        DAF_ASSERT_EQUAL(approx(entry.value, -6.5f), true, "Enter commits what was typed, all of it replaced");
        DAF_ASSERT_EQUAL(entry.last.editing || gui.entry.editing != 0, false, "and closes the field");
        entry.step();
        DAF_ASSERT_EQUAL(gui.textFieldOpen, false, "the shortcuts come back");
    }
    {
        Harness gui;
        EntryRig entry(gui, -3.0f);
        bool committed = false;
        entry.click();
        entry.step();
        entry.step();
        gui.type("-INF");
        entry.step();
        gui.key(ImGuiKey_Enter, true);
        entry.step();
        committed = entry.last.committed && entry.last.changed;
        gui.key(ImGuiKey_Enter, false);
        entry.step();
        DAF_ASSERT_EQUAL(committed, true, "the codec's own words parse");
        DAF_ASSERT_EQUAL(approx(entry.value, -100.0f), true, "to its own value");
    }
    {
        Harness gui;
        EntryRig entry(gui, -3.0f);
        bool cancelled = false;
        entry.click();
        entry.step();
        entry.step();
        gui.type("12");
        entry.step();
        gui.key(ImGuiKey_Escape, true);
        entry.step();
        cancelled = entry.last.cancelled;
        gui.key(ImGuiKey_Escape, false);
        entry.step();
        DAF_ASSERT_EQUAL(cancelled, true, "Escape cancels");
        DAF_ASSERT_EQUAL(approx(entry.value, -3.0f, 0.0f) && gui.entry.editing == 0, true,
                         "leaving the value and closing the field");
    }
    {
        Harness gui;
        EntryRig entry(gui, -3.0f);
        entry.click();
        entry.step();
        entry.step();
        gui.type("loud");
        entry.step();
        entry.tap(ImGuiKey_Enter);
        DAF_ASSERT_EQUAL(approx(entry.value, -3.0f, 0.0f), true, "text that does not parse changes nothing");
        DAF_ASSERT_EQUAL(gui.entry.editing, (ImGuiID) 0, "and the field closes");
    }
    {
        Harness gui;
        EntryRig entry(gui, -3.0f);
        entry.codec.parse = parseAnything;
        entry.click();
        entry.step();
        entry.step();
        entry.tap(ImGuiKey_Backspace);
        DAF_ASSERT_EQUAL(gui.entry.text[0] == 0 && gui.entry.editing != 0, true, "Backspace empties the readout");
        entry.tap(ImGuiKey_Enter);
        DAF_ASSERT_EQUAL(approx(entry.value, -3.0f, 0.0f), true,
                         "an emptied field commits nothing, whatever the codec makes of nothing");
        DAF_ASSERT_EQUAL(gui.entry.editing, (ImGuiID) 0, "and the field closes");
    }
    {
        Harness gui;
        EntryRig entry(gui, -3.0f);
        entry.click();
        entry.step();
        entry.drawn = false;
        entry.step();
        entry.drawn = true;
        entry.step();
        DAF_ASSERT_EQUAL(entry.last.cancelled && !entry.last.editing, true,
                         "a field that went undrawn is abandoned, not left open");
    }
    {
        Harness gui;
        gui.withEntry = false;
        EntryRig entry(gui, -3.0f);
        entry.click();
        entry.step();
        DAF_ASSERT_EQUAL(entry.last.editing || gui.textFieldOpen, false, "without an EntryState it is a readout");
        DAF_ASSERT_EQUAL(gui.glyphVertices() > 0, true, "that still shows its text");
    }
    {
        Harness gui;
        EntryRig entry(gui, -12.25f);
        entry.readout = nullptr;
        entry.click();
        entry.step();
        DAF_ASSERT_EQUAL(std::strcmp(gui.entry.text, "-12.2") == 0 || std::strcmp(gui.entry.text, "-12.3") == 0,
                         true, "without a readout the codec formats it");
    }
    {
        Harness gui;
        EntryRig entry(gui, -12.25f);
        entry.readout = "-12.2";
        bool committed = false;
        entry.click();
        entry.step();
        entry.step();
        gui.move(300.0f, 300.0f);
        entry.step();
        gui.button(ImGuiMouseButton_Left, true);
        entry.step();
        committed = entry.last.committed;
        gui.button(ImGuiMouseButton_Left, false);
        entry.step();
        DAF_ASSERT_EQUAL(gui.entry.editing, (ImGuiID) 0, "clicking away closes an untouched field");
        DAF_ASSERT_EQUAL(committed || !approx(entry.value, -12.25f, 0.0f), false,
                         "and leaves the value, not the rounded readout it opened with");
    }
    {
        Harness gui;
        EntryRig entry(gui, -12.25f);
        entry.readout = "-12.2";
        entry.click();
        entry.step();
        entry.step();
        entry.tap(ImGuiKey_Enter);
        DAF_ASSERT_EQUAL(approx(entry.value, -12.25f, 0.0f) && gui.entry.editing == 0, true,
                         "Enter on an untouched field closes it and leaves the value");
    }
    {
        Harness gui;
        EntryRig entry(gui, -12.25f);
        entry.readout = "-12.2";
        entry.click();
        entry.step();
        entry.step();
        gui.type("-6");
        entry.step();
        gui.move(300.0f, 300.0f);
        entry.step();
        gui.button(ImGuiMouseButton_Left, true);
        entry.step();
        gui.button(ImGuiMouseButton_Left, false);
        entry.step();
        DAF_ASSERT_EQUAL(approx(entry.value, -6.0f, 0.0f), true, "clicking away commits what was typed");
    }
    return 0;
}

// --------------------------------------------------------------------------------------------------------------------
// modulePill

static int testModulePill()
{
    {
        // A pill that changes size while it is held keeps the half the press landed on.
        Harness gui;
        float right = 300.0f;
        bool anyClick = false;
        const auto draw = [&](dw::Context& ctx) {
            const dw::PillResult pill = dw::modulePill(ctx, "##resized", ImVec2(100.0f, 160.0f),
                                                       ImVec2(right, 180.0f), "COMP", false, 0);
            anyClick = anyClick || pill.toggled || pill.labelClicked;
        };
        gui.move(135.0f, 170.0f); // on the LED, which takes the first 40 px of a 200 px pill
        gui.frames(2, draw);
        gui.button(ImGuiMouseButton_Left, true);
        gui.frame(draw);
        right = 200.0f; // 20 px of LED now, and the pointer is over the label
        gui.frames(2, draw);
        gui.button(ImGuiMouseButton_Left, false);
        gui.frame(draw);
        DAF_ASSERT_EQUAL(anyClick, false, "a press on the LED let go over the label of the shrunk pill clicks neither");
    }
    const ImVec2 tl(20.0f, 20.0f);
    const ImVec2 br(220.0f, 40.0f);
    {
        Harness gui;
        dw::PillResult pill;
        bool rightClicked = false;
        const auto draw = [&](dw::Context& ctx) {
            pill = dw::modulePill(ctx, "##pill", tl, br, "COMP", true, 0);
            rightClicked = rightClicked || pill.rightClicked;
        };
        gui.move(150.0f, 30.0f);
        gui.frame(draw);
        DAF_ASSERT_EQUAL(gui.hasColour(gui.theme.lampOn), true, "an accent of 0 lights the lamp colour");
        DAF_ASSERT_EQUAL(pill.meterTl.x == tl.x && pill.meterBr.x == tl.x && pill.meterTl.y == tl.y, true,
                         "no slot when none was asked for");
        gui.button(ImGuiMouseButton_Right, true);
        gui.frame(draw);
        gui.button(ImGuiMouseButton_Right, false);
        gui.frame(draw);
        DAF_ASSERT_EQUAL(rightClicked, true, "a right-click is reported");
        DAF_ASSERT_EQUAL(pill.toggled || pill.labelClicked, false, "and is neither half's click");

        bool toggled = false;
        bool labelClicked = false;
        gui.move(30.0f, 30.0f);
        gui.frame(draw);
        gui.button(ImGuiMouseButton_Left, true);
        gui.frame(draw);
        gui.button(ImGuiMouseButton_Left, false);
        gui.frame(draw);
        toggled = pill.toggled;
        gui.move(150.0f, 30.0f);
        gui.frame(draw);
        gui.button(ImGuiMouseButton_Left, true);
        gui.frame(draw);
        gui.button(ImGuiMouseButton_Left, false);
        gui.frame(draw);
        labelClicked = pill.labelClicked;
        DAF_ASSERT_EQUAL(toggled && labelClicked, true, "the LED and the label still split the clicks");
    }
    {
        Harness gui;
        gui.move(500.0f, 500.0f);
        dw::PillStyle bare;
        bare.framed = false;
        gui.frame([&](dw::Context& ctx) { dw::modulePill(ctx, "##pill", tl, br, "EQ", false, 0); });
        const size_t framedVertices = gui.vertices.size();
        DAF_ASSERT_EQUAL(gui.hasColour(gui.theme.textBypassed), true, "a framed bypassed label is dim");
        DAF_ASSERT_EQUAL(gui.hasColour(gui.theme.pillBorder), true, "a framed pill has its border");
        gui.frame([&](dw::Context& ctx) { dw::modulePill(ctx, "##pill", tl, br, "EQ", false, 0, bare); });
        DAF_ASSERT_EQUAL(gui.vertices.size() < framedVertices, true, "a bare header draws less");
        DAF_ASSERT_EQUAL(gui.hasColour(gui.theme.pillBorder), false, "no border");
        DAF_ASSERT_EQUAL(gui.hasColour(dw::withAlpha(gui.theme.pillFill, 0.92f)), false, "no fill");
        DAF_ASSERT_EQUAL(gui.hasColour(gui.theme.pillTextBare), true,
                         "and its bypassed label is set lighter, to read on the section's colour");
    }
    {
        Harness gui;
        gui.move(500.0f, 500.0f);
        dw::PillResult pill;
        dw::PillStyle right;
        right.meter = dw::PillMeter::right;
        gui.frame([&](dw::Context& ctx) { pill = dw::modulePill(ctx, "##pill", tl, br, "COMP", true, 0, right); });
        DAF_ASSERT_EQUAL(pill.meterTl.x > tl.x + 40.0f && pill.meterBr.x < br.x && pill.meterTl.x < pill.meterBr.x,
                         true, "a right slot sits in the label half");
        DAF_ASSERT_EQUAL(approx(pill.meterBr.x - pill.meterTl.x, 47.0f), true, "sized from the pill, at most 47");
        DAF_ASSERT_EQUAL(pill.meterTl.y >= tl.y && pill.meterBr.y <= br.y && pill.meterTl.y < pill.meterBr.y, true,
                         "inside the pill's height");

        right.meterWidth = 30.0f;
        gui.frame([&](dw::Context& ctx) { pill = dw::modulePill(ctx, "##pill", tl, br, "COMP", true, 0, right); });
        DAF_ASSERT_EQUAL(approx(pill.meterBr.x - pill.meterTl.x, 30.0f), true, "or as wide as asked");

        dw::PillStyle below;
        below.meter = dw::PillMeter::below;
        const ImVec2 tallBr(60.0f, 56.0f);
        gui.frame([&](dw::Context& ctx) { pill = dw::modulePill(ctx, "##pill", tl, tallBr, "COMP", true, 0, below); });
        DAF_ASSERT_EQUAL(pill.meterTl.y >= tl.y + 16.0f && pill.meterBr.y <= tallBr.y, true,
                         "a slot below sits under the header row");
        DAF_ASSERT_EQUAL(pill.meterBr.x - pill.meterTl.x > 36.0f, true, "across the pill");
        DAF_ASSERT_EQUAL(gui.allInside(tl, tallBr, 1.5f), true, "and the stacked pill stays in its box");
    }
    {
        // 60 px with a 47 px slot leaves the label nothing: it is left out, not drawn over the slot.
        Harness gui;
        gui.move(500.0f, 500.0f);
        dw::PillResult pill;
        dw::PillStyle right;
        right.meter = dw::PillMeter::right;
        right.meterWidth = 47.0f;
        const ImVec2 narrowBr(80.0f, 40.0f);
        const auto draw = [&](dw::Context& ctx) {
            pill = dw::modulePill(ctx, "##pill", tl, narrowBr, "COMPRESSOR", true, 0, right);
        };
        gui.frame(draw);
        DAF_ASSERT_EQUAL(gui.glyphVertices(), 0, "a label with no room is left out");

        right.meterWidth = 20.0f;
        gui.frame(draw);
        const float dividerX = tl.x + (narrowBr.x - tl.x) * 0.20f;
        DAF_ASSERT_EQUAL(gui.glyphVertices() > 0, true, "with some room it is drawn");
        DAF_ASSERT_EQUAL(gui.glyphsBetween(dividerX, pill.meterTl.x), true, "inside the room it has");
    }
    return 0;
}

// --------------------------------------------------------------------------------------------------------------------
// needleMeter

static int testNeedleScales()
{
    const dw::NeedleScale& vu = dw::consoleVuScale();
    DAF_ASSERT_EQUAL(approx(dw::needleDeflection(vu, -20.0f), 0.0f), true, "console VU rests at -20");
    DAF_ASSERT_EQUAL(approx(dw::needleDeflection(vu, -10.0f), 0.22f), true, "-10 where the face prints it");
    DAF_ASSERT_EQUAL(approx(dw::needleDeflection(vu, 0.0f), 0.605f), true, "0 VU where the face prints it");
    DAF_ASSERT_EQUAL(approx(dw::needleDeflection(vu, 3.0f), 1.0f), true, "+3 at full deflection");
    DAF_ASSERT_EQUAL(approx(dw::needleDeflection(vu, -1.5f), 0.5325f), true, "linear between printed marks");
    DAF_ASSERT_EQUAL(approx(dw::needleDeflection(vu, -40.0f), 0.0f) && approx(dw::needleDeflection(vu, 12.0f), 1.0f),
                     true, "pinned at the stops");
    DAF_ASSERT_EQUAL(vu.red && approx(vu.redFrom, 0.0f), true, "red from 0");

    int numbered = 0;
    for (int i = 0; i < vu.tickCount; ++i)
        if (vu.ticks[i].label != nullptr)
            ++numbered;
    DAF_ASSERT_EQUAL(numbered, 7, "the console face numbers -20, 10, 7, 5, 3, 0 and +3");

    const dw::NeedleScale& tape = dw::tapeMachineVuScale();
    DAF_ASSERT_EQUAL(approx(dw::needleDeflection(tape, 0.0f), 0.70794578f), true,
                     "the tape meter is the broadcast amplitude law");

    const dw::NeedleMeterStyle console = dw::consoleVuStyle();
    DAF_ASSERT_EQUAL(console.kind == dw::NeedleFace::console && console.hub == dw::NeedleHub::chrome, true,
                     "the console preset is the console face with a chrome hub");
    DAF_ASSERT_EQUAL(console.peakLed && approx(console.labelMinWidth, 88.0f), true,
                     "with its PEAK lamp and its numbers dropped under 88 px");
    DAF_ASSERT_EQUAL(console.secondNeedle == IM_COL32(0x8a, 0x28, 0x28, 0xff), true, "and an oxblood second needle");

    const dw::NeedleMeterStyle tapeStyle = dw::tapeMachineVuStyle();
    DAF_ASSERT_EQUAL(tapeStyle.kind == dw::NeedleFace::tapeMachine && tapeStyle.hub == dw::NeedleHub::pin
                         && !tapeStyle.peakLed && !tapeStyle.glass,
                     true, "the tape preset");
    return 0;
}

static int testNeedleMeter()
{
    Harness gui;
    gui.move(-100.0f, -100.0f);
    const ImU32 lit = IM_COL32(0xff, 0x30, 0x30, 0xff);

    // Every face, one needle and two, lamp lit and dark: drawn inside its box, and the
    // same twice over.
    const dw::NeedleMeterStyle styles[3] = { dw::NeedleMeterStyle(), dw::consoleVuStyle(), dw::tapeMachineVuStyle() };
    const dw::NeedleScale* const scales[3] = { &dw::broadcastVuScale(), &dw::consoleVuScale(),
                                               &dw::tapeMachineVuScale() };
    for (int face = 0; face < 3; ++face)
    {
        dw::NeedleMeterStyle style = styles[face];
        if (face == 0)
        {
            style.bezel = IM_COL32(0xa8, 0x8c, 0x60, 0xff);
            style.peakLed = true;
        }
        const ImVec2 tl(40.0f, 40.0f);
        const ImVec2 br(face == 2 ? 140.0f : 240.0f, face == 2 ? 72.0f : 160.0f);

        dw::NeedleReading reading;
        reading.deflection = 0.4f;
        gui.frame([&](dw::Context& ctx) { dw::needleMeter(ctx, tl, br, reading, *scales[face], style); });
        const std::vector<ImDrawVert> single = gui.vertices;
        DAF_ASSERT_EQUAL(gui.allInside(tl, br, 1.5f), true, "a needle meter draws inside its box");
        DAF_ASSERT_EQUAL(gui.hasColour(style.secondNeedle != 0 ? style.secondNeedle
                                                                : IM_COL32(0x8a, 0x28, 0x28, 0xff)),
                         false, "one reading draws one needle");

        gui.frame([&](dw::Context& ctx) { dw::needleMeter(ctx, tl, br, 0.4f, *scales[face], style); });
        DAF_ASSERT_EQUAL(gui.vertices.size() == single.size()
                             && std::memcmp(gui.vertices.data(), single.data(),
                                            single.size() * sizeof(ImDrawVert)) == 0,
                         true, "the deflection overload is a one-needle reading");

        reading.second = 0.7f;
        reading.hasSecond = true;
        gui.frame([&](dw::Context& ctx) { dw::needleMeter(ctx, tl, br, reading, *scales[face], style); });
        DAF_ASSERT_EQUAL(gui.hasColour(IM_COL32(0x8a, 0x28, 0x28, 0xff)), true, "a second needle in oxblood");
        DAF_ASSERT_EQUAL(gui.allInside(tl, br, 1.5f), true, "still inside its box");

        DAF_ASSERT_EQUAL(gui.hasColour(lit), false, "the PEAK lamp is dark until a peak");
        reading.peak = true;
        gui.frame([&](dw::Context& ctx) { dw::needleMeter(ctx, tl, br, reading, *scales[face], style); });
        DAF_ASSERT_EQUAL(gui.hasColour(lit), style.peakLed, "a peak lights the lamp of a face that has one");
        const std::vector<ImDrawVert> first = gui.vertices;
        gui.frame([&](dw::Context& ctx) { dw::needleMeter(ctx, tl, br, reading, *scales[face], style); });
        DAF_ASSERT_EQUAL(gui.vertices.size() == first.size()
                             && std::memcmp(gui.vertices.data(), first.data(), first.size() * sizeof(ImDrawVert))
                                    == 0,
                         true, "and the same reading draws the same frame");
    }

    // The console face's numbers and captions go below 88 px; its ticks stay.
    {
        const dw::NeedleMeterStyle style = dw::consoleVuStyle();
        dw::NeedleReading reading;
        gui.frame([&](dw::Context& ctx) {
            dw::needleMeter(ctx, ImVec2(10.0f, 10.0f), ImVec2(130.0f, 90.0f), reading, dw::consoleVuScale(), style);
        });
        const int wide = gui.glyphVertices();
        const size_t wideVertices = gui.vertices.size();
        gui.frame([&](dw::Context& ctx) {
            dw::needleMeter(ctx, ImVec2(10.0f, 10.0f), ImVec2(90.0f, 90.0f), reading, dw::consoleVuScale(), style);
        });
        DAF_ASSERT_EQUAL(wide > 0, true, "a wide console face prints its numbers");
        DAF_ASSERT_EQUAL(gui.glyphVertices(), 0, "a narrow one prints none");
        DAF_ASSERT_EQUAL(gui.vertices.size() > wideVertices / 2, true, "but keeps its face and ticks");

        dw::NeedleMeterStyle always = style;
        always.labelMinWidth = 0.0f;
        gui.frame([&](dw::Context& ctx) {
            dw::needleMeter(ctx, ImVec2(10.0f, 10.0f), ImVec2(90.0f, 90.0f), reading, dw::consoleVuScale(), always);
        });
        DAF_ASSERT_EQUAL(gui.glyphVertices() > 0, true, "a face with no minimum prints at any width");
    }

    // The plain face keeps its numbers by default and drops them when asked.
    {
        dw::NeedleMeterStyle style;
        style.legend = "VU";
        style.labelMinWidth = 110.0f;
        gui.frame([&](dw::Context& ctx) {
            dw::needleMeter(ctx, ImVec2(10.0f, 10.0f), ImVec2(100.0f, 80.0f), 0.5f, dw::broadcastVuScale(), style);
        });
        DAF_ASSERT_EQUAL(gui.glyphVertices(), 0, "the plain face drops its print under its minimum");
        style.labelMinWidth = 0.0f;
        gui.frame([&](dw::Context& ctx) {
            dw::needleMeter(ctx, ImVec2(10.0f, 10.0f), ImVec2(100.0f, 80.0f), 0.5f, dw::broadcastVuScale(), style);
        });
        DAF_ASSERT_EQUAL(gui.glyphVertices() > 0, true, "and keeps it without one");
    }

    // A console face too small for its dial keeps to its box.
    {
        const ImVec2 tl(200.0f, 200.0f);
        const ImVec2 br(216.0f, 212.0f);
        dw::NeedleReading reading;
        reading.deflection = 0.6f;
        reading.peak = true;
        gui.frame([&](dw::Context& ctx) { dw::needleMeter(ctx, tl, br, reading, dw::consoleVuScale(), dw::consoleVuStyle()); });
        DAF_ASSERT_EQUAL(gui.vertices.empty(), false, "a tiny console face still draws");
        DAF_ASSERT_EQUAL(gui.allInside(tl, br, 1.0f), true, "inside its box");
    }
    return 0;
}

// --------------------------------------------------------------------------------------------------------------------
// togglePlate

static int testTogglePlate()
{
    Harness gui;
    const ImVec2 tl(20.0f, 20.0f);
    const ImVec2 br(56.0f, 41.0f);
    dw::ButtonResult result;
    bool clicked = false;
    bool rightClicked = false;
    bool on = false;
    const auto draw = [&](dw::Context& ctx) {
        result = dw::togglePlate(ctx, "##hp", tl, br, "HP", on);
        clicked = clicked || result.clicked;
        rightClicked = rightClicked || result.rightClicked;
    };

    gui.move(500.0f, 500.0f);
    gui.frame(draw);
    DAF_ASSERT_EQUAL(gui.hasColour(gui.theme.lampOn), false, "off does not light");
    DAF_ASSERT_EQUAL(gui.hasColour(gui.theme.plateFace), true, "off is the grey cap");
    DAF_ASSERT_EQUAL(gui.hasColour(gui.theme.textValue), true, "with a neutral legend");
    DAF_ASSERT_EQUAL(gui.allInside(tl, br, 1.0f), true, "drawn inside its box");

    on = true;
    gui.frame(draw);
    DAF_ASSERT_EQUAL(gui.hasColour(gui.theme.lampOn), true, "on lights the cap in the lamp colour");
    DAF_ASSERT_EQUAL(gui.hasColour(gui.theme.plateFace), false, "the grey cap is gone");
    DAF_ASSERT_EQUAL(gui.hasColour(gui.theme.textOn), true, "with a dark legend on it");
    DAF_ASSERT_EQUAL(gui.theme.lampOn == IM_COL32(0x60, 0xd0, 0x60, 0xff), true, "and that colour is 0x60d060");

    dw::TogglePlateStyle red;
    red.lit = IM_COL32(0xd0, 0x30, 0x30, 0xff);
    gui.frame([&](dw::Context& ctx) { dw::togglePlate(ctx, "##arm", tl, br, "ARM", true, red); });
    DAF_ASSERT_EQUAL(gui.hasColour(red.lit) && !gui.hasColour(gui.theme.lampOn), true,
                     "a switch that is not \"in\" can light its own colour");

    gui.move(38.0f, 30.0f);
    gui.frame(draw);
    gui.button(ImGuiMouseButton_Left, true);
    gui.frame(draw);
    gui.button(ImGuiMouseButton_Left, false);
    gui.frame(draw);
    DAF_ASSERT_EQUAL(clicked, true, "a click is reported");
    gui.button(ImGuiMouseButton_Right, true);
    gui.frame(draw);
    gui.button(ImGuiMouseButton_Right, false);
    gui.frame(draw);
    DAF_ASSERT_EQUAL(rightClicked, true, "and a right-click");
    return 0;
}

// Too small to draw, so too small to click: nothing invisible toggles a setting.
static int testTogglePlateTooSmall()
{
    {
        Harness small;
        bool any = false;
        const auto tiny = [&](dw::Context& ctx) {
            const dw::ButtonResult r = dw::togglePlate(ctx, "##tiny", ImVec2(20.0f, 20.0f), ImVec2(25.0f, 40.0f),
                                                       "HP", false);
            any = any || r.clicked || r.rightClicked || r.hovered;
        };
        small.move(22.0f, 30.0f);
        small.frames(2, tiny);
        small.button(ImGuiMouseButton_Left, true);
        small.frame(tiny);
        small.button(ImGuiMouseButton_Left, false);
        small.frame(tiny);
        DAF_ASSERT_EQUAL(any || !small.vertices.empty(), false, "an undersized plate draws nothing and takes no click");
    }
    return 0;
}

// --------------------------------------------------------------------------------------------------------------------

static float advance(ImFont* const font, const float size, const char* const str)
{
    return font->CalcTextSizeA(size, FLT_MAX, 0.0f, str).x;
}

static int testBuildFonts()
{
    {
        ImFontAtlas atlas;
        const dw::Fonts fonts = dw::buildFonts(atlas, daf_resources::dejavusans_ttf,
                                               (int) daf_resources::dejavusans_ttf_size, 1.0f);
        DAF_ASSERT_EQUAL(atlas.Fonts.Size, 8, "no bold TTF bakes the regular faces alone");
        DAF_ASSERT_EQUAL(fonts.captionBold == fonts.caption && fonts.labelBold == fonts.label
                         && fonts.pillBold == fonts.pill && fonts.titleBold == fonts.title
                         && fonts.valueBold == fonts.value, true,
                         "and each bold role is the regular face of its role");
    }
    {
        ImFontAtlas atlas;
        const dw::Fonts fonts = dw::buildFonts(atlas, daf_resources::dejavusans_ttf,
                                               (int) daf_resources::dejavusans_ttf_size,
                                               daf_resources::dejavusans_bold_ttf,
                                               (int) daf_resources::dejavusans_bold_ttf_size, 1.0f);
        DAF_ASSERT_EQUAL(atlas.Fonts.Size, 13, "a bold TTF adds five faces");
        DAF_ASSERT_EQUAL(atlas.Fonts.back() == fonts.textEntry, true, "and the text entry face is still the last");
        DAF_ASSERT_EQUAL(atlas.Build(), true, "the atlas builds");

        ImFont* const regular[] = { fonts.caption, fonts.label, fonts.pill, fonts.title, fonts.value };
        ImFont* const bold[] = { fonts.captionBold, fonts.labelBold, fonts.pillBold, fonts.titleBold, fonts.valueBold };
        for (int i = 0; i < 5; ++i)
        {
            DAF_ASSERT_EQUAL(bold[i] != nullptr && bold[i] != regular[i], true, "each bold role is a face of its own");
            DAF_ASSERT_EQUAL(approx(bold[i]->FontSize, regular[i]->FontSize), true,
                             "baked at the size of its regular face");
            DAF_ASSERT_EQUAL(advance(bold[i], 10.0f, "MASTER 0.0") > advance(regular[i], 10.0f, "MASTER 0.0"),
                             true, "and sets the same text wider than the regular face");
            DAF_ASSERT_EQUAL(bold[i]->FindGlyphNoFallback((ImWchar) 0x2212) != nullptr
                             && bold[i]->FindGlyphNoFallback((ImWchar) 0x221e) != nullptr, true,
                             "with the console's marks");
        }
    }
    return 0;
}

// --------------------------------------------------------------------------------------------------------------------

// --------------------------------------------------------------------------------------------------------------------
// knobs and readouts out of the pointer's reach

static int testUnreachedItems()
{
    // A knob or a readout the pointer is not over, with no press holding it, skips the hover
    // and press bookkeeping but is still the last item, with its own id and rectangle.
    Harness gui;
    ImGuiID knobId = 0, knobItem = 0, readoutId = 0, readoutItem = 0;
    float reach = 0.0f;
    ImVec2 knobRect;
    bool knobHovered = true;
    const auto frame = [&] {
        gui.frame([&](dw::Context& ctx) {
            knobId = ImGui::GetID("##knob");
            dw::knob(ctx, "##knob", ImVec2(100.0f, 100.0f), 20.0f, 0.5f, dw::Range(0.0f, 1.0f), 0.5f);
            knobItem = ImGui::GetItemID();
            knobRect = ImGui::GetItemRectMin();
            knobHovered = ImGui::IsItemHovered();
            ImGui::PushID("##entry");
            readoutId = ImGui::GetID("##readout");
            ImGui::PopID();
            dw::valueEntry(ctx, "##entry", ImVec2(200.0f, 90.0f), ImVec2(260.0f, 110.0f), 1.0f, "1.0",
                           dw::ValueCodec());
            readoutItem = ImGui::GetItemID();
            reach = ImGui::GetCurrentWindow()->DC.CursorMaxPos.y;
        });
    };

    gui.move(600.0f, 600.0f);
    frame();
    DAF_ASSERT_EQUAL(knobItem == knobId && readoutItem == readoutId, true,
                     "out of the pointer's reach, each is still the last item for its caller");
    DAF_ASSERT_EQUAL(approx(knobRect.x, 80.0f) && approx(knobRect.y, 80.0f) && !knobHovered, true,
                     "with its own rectangle, and not hovered");
    DAF_ASSERT_EQUAL(reach >= 119.0f, true, "the window's content still reaches past them");
    gui.move(100.0f, 100.0f);
    frame();
    DAF_ASSERT_EQUAL(knobItem == knobId, true, "a knob under the pointer is one");
    gui.move(230.0f, 100.0f);
    frame();
    DAF_ASSERT_EQUAL(readoutItem == readoutId, true, "and so is a readout");
    return 0;
}

// --------------------------------------------------------------------------------------------------------------------
// geometry stamp

static int testGeometryStamp()
{
    Harness gui;
    dw::GeometryStamp stamp;
    int recordings = 0, first = 0, second = 0;
    bool held = false;
    ImVec2 firstAt, secondAt, halfAt;
    gui.frame([&](dw::Context& ctx) {
        const auto rectangle = [&](dw::Context& c, const ImVec2 at) {
            ++recordings;
            c.dl->AddRectFilled(at, ImVec2(at.x + 10.0f, at.y + 5.0f), IM_COL32_WHITE);
        };
        const int before = ctx.dl->VtxBuffer.Size;
        stamp.draw(ctx, ImVec2(100.0f, 50.0f), dw::GeometryStamp::keyOf({ 1.0f }), rectangle);
        first = ctx.dl->VtxBuffer.Size - before;
        firstAt = ctx.dl->VtxBuffer[before].pos;
        const int middle = ctx.dl->VtxBuffer.Size;
        stamp.draw(ctx, ImVec2(200.0f, 70.0f), dw::GeometryStamp::keyOf({ 1.0f }), rectangle);
        second = ctx.dl->VtxBuffer.Size - middle;
        secondAt = ctx.dl->VtxBuffer[middle].pos;
        held = stamp.holds(ctx, ImVec2(200.0f, 70.0f), dw::GeometryStamp::keyOf({ 1.0f }));
        stamp.draw(ctx, ImVec2(0.0f, 0.0f), dw::GeometryStamp::keyOf({ 2.0f }), rectangle);
        const int fractional = ctx.dl->VtxBuffer.Size;
        stamp.draw(ctx, ImVec2(10.5f, 20.25f), dw::GeometryStamp::keyOf({ 2.0f }), rectangle);
        halfAt = ctx.dl->VtxBuffer[fractional].pos;
    });
    DAF_ASSERT_EQUAL(approx(halfAt.x, 10.5f) && approx(halfAt.y, 20.25f), true,
                     "a fraction of a pixel records anew and lands where it was asked to");
    DAF_ASSERT_EQUAL(recordings, 3, "a key or a fraction of a pixel it has not seen records");
    DAF_ASSERT_EQUAL(held, true, "it holds the key it recorded");
    DAF_ASSERT_EQUAL(first == 4 && second == 4, true, "every draw adds the recorded rectangle");
    DAF_ASSERT_EQUAL(approx(secondAt.x - firstAt.x, 100.0f) && approx(secondAt.y - firstAt.y, 20.0f), true,
                     "each at its own origin");
    return 0;
}

static int testGeometryStampText()
{
    // Text a stamp copies lands where drawing it directly does, half a pixel before the
    // recording's origin or after it.
    for (const float offset : { -0.5f, 0.5f })
    {
        Harness text;
        dw::GeometryStamp labels;
        bool same = false;
        text.frame([&](dw::Context& ctx) {
            const ImVec2 origin(100.0f, 50.0f);
            const int direct = ctx.dl->VtxBuffer.Size;
            dw::text(ctx, ctx.fonts->label, 11.0f, ImVec2(origin.x + offset, origin.y + offset), 40.0f, IM_COL32_WHITE,
                     "Hi", dw::Align::left);
            const int stamped = ctx.dl->VtxBuffer.Size;
            labels.draw(ctx, origin, dw::GeometryStamp::keyOf({ offset }), [&](dw::Context& c, const ImVec2 at) {
                dw::text(c, c.fonts->label, 11.0f, ImVec2(at.x + offset, at.y + offset), 40.0f, IM_COL32_WHITE, "Hi",
                         dw::Align::left);
            });
            same = stamped > direct && ctx.dl->VtxBuffer.Size - stamped == stamped - direct;
            for (int i = 0; same && i < stamped - direct; ++i)
                same = approx(ctx.dl->VtxBuffer[direct + i].pos.x, ctx.dl->VtxBuffer[stamped + i].pos.x)
                    && approx(ctx.dl->VtxBuffer[direct + i].pos.y, ctx.dl->VtxBuffer[stamped + i].pos.y);
        });
        DAF_ASSERT_EQUAL(same, true, "a copied label lands on the pixels a drawn one does");
    }
    return 0;
}

static void countCallback(const ImDrawList*, const ImDrawCmd*) {}

static int testGeometryStampCallback()
{
    // A recording with a callback in it is drawn directly, callback and all, every time.
    Harness gui;
    dw::GeometryStamp stamp;
    int callbacks = 0;
    gui.frame([&](dw::Context& ctx) {
        for (int i = 0; i < 2; ++i)
            stamp.draw(ctx, ImVec2(10.0f * static_cast<float>(i), 0.0f), dw::GeometryStamp::keyOf({ 1.0f }),
                       [](dw::Context& c, const ImVec2 at) {
                           c.dl->AddRectFilled(at, ImVec2(at.x + 4.0f, at.y + 4.0f), IM_COL32_WHITE);
                           c.dl->AddCallback(countCallback, nullptr);
                       });
        for (const ImDrawCmd& command : ctx.dl->CmdBuffer)
            if (command.UserCallback == countCallback)
                ++callbacks;
    });
    DAF_ASSERT_EQUAL(callbacks, 2, "each draw keeps the recording's callback");
    return 0;
}

static int testUnreachedItemsTakeNextItemSettings()
{
    // Settings made for the next item are taken by a knob or a readout out of the pointer's
    // reach, not left for the item after it.
    Harness gui;
    bool knobLeft = true, readoutLeft = true;
    gui.move(600.0f, 600.0f);
    gui.frame([&](dw::Context& ctx) {
        ImGui::SetNextItemAllowOverlap();
        dw::knob(ctx, "##knob", ImVec2(100.0f, 100.0f), 20.0f, 0.5f, dw::Range(0.0f, 1.0f), 0.5f);
        knobLeft = GImGui->NextItemData.ItemFlags != ImGuiItemFlags_None;
        ImGui::SetNextItemAllowOverlap();
        dw::valueEntry(ctx, "##entry", ImVec2(200.0f, 90.0f), ImVec2(260.0f, 110.0f), 1.0f, "1.0", dw::ValueCodec());
        readoutLeft = GImGui->NextItemData.ItemFlags != ImGuiItemFlags_None;
    });
    DAF_ASSERT_EQUAL(knobLeft, false, "a knob takes the settings made for it");
    DAF_ASSERT_EQUAL(readoutLeft, false, "and so does a readout");
    return 0;
}

int main()
{
    int failures = 0;
    failures += testRangeAnchors();
    failures += testRangeInterval();
    failures += testKnobDrag();
    failures += testKnobReset();
    failures += testKnobQueuedClicks();
    failures += testKnobRightClickAndWheel();
    failures += testClicksNeedTheirPress();
    failures += testRightClickNeedsItsPress();
    failures += testDragEndsUndrawn();
    failures += testMacCtrlClick();
    failures += testFader();
    failures += testValueEntry();
    failures += testModulePill();
    failures += testNeedleScales();
    failures += testNeedleMeter();
    failures += testTogglePlate();
    failures += testTogglePlateTooSmall();
    failures += testBuildFonts();
    failures += testWithoutDragState();
    failures += testUnreachedItems();
    failures += testGeometryStamp();
    failures += testGeometryStampText();
    failures += testGeometryStampCallback();
    failures += testUnreachedItemsTakeNextItemSettings();

    if (failures != 0)
    {
        d_stderr2("%d DuskWidgets test groups failed", failures);
        return 1;
    }
    d_stdout("DuskWidgets: all test groups passed");
    return 0;
}

// --------------------------------------------------------------------------------------------------------------------
