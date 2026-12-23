/*
 * Dusk console widgets for DAF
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

// The mixing-console widget set shared by Dusk Studio and the Dusk plug-in UIs: the
// knob with its pre-rendered dome, the full-travel fader, the segmented meter, the
// gain-reduction column, the needle meter, the module header pill, buttons, the toggle
// plate, the drag value bubble, the text field and the click-to-type readout.
//
// The set depends on Dear ImGui only, not on DGL, so a host that already has an ImGui
// context can use it whatever windowing it runs on. Every widget draws through the
// caller's ImDrawList and takes its colours from a Theme the caller owns, so nothing
// here carries application state.
//
// Values go in and come back out: a widget never writes through a pointer, so the
// caller decides whether a parameter lives in an atomic, in a host parameter or in a
// plain float.

#pragma once

#define IMGUI_DEFINE_MATH_OPERATORS

#include "DearImGui/imgui.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>

namespace DuskWidgets {

// --------------------------------------------------------------------------------------------------------------------
// colour helpers, in ImGui's own channel order

ImU32 withAlpha(ImU32 colour, float alpha) noexcept;
// JUCE's Colour::brighter / ::darker, so a theme ported from a JUCE look-and-feel lands
// on the same shades rather than something merely similar.
ImU32 brighter(ImU32 colour, float amount) noexcept;
ImU32 darker(ImU32 colour, float amount) noexcept;
ImU32 lerpColour(ImU32 a, ImU32 b, float t) noexcept;

// --------------------------------------------------------------------------------------------------------------------

/**
   A skewed value range with the same shape as a JUCE NormalisableRange, so a knob
   sweep lands on the value the same control would produce in a JUCE UI.

   `start` and `end` are the values at the two ends of the travel, so a range whose
   start is above its end turns the other way.
 */
struct Range {
    float start;
    float end;
    float skew;

    // The step a value snaps to, counted from the lower end of the range; 0 snaps
    // nothing. A stepped knob is a range of choice indices with an interval of 1.
    float interval;

    // A travel law given as a table, which takes over from `skew` when it holds two
    // anchors or more: anchors[i] is the value at travel i / (anchorCount - 1), and the
    // value is linear in travel between two anchors. The table must rise or fall all
    // the way, with no two neighbours alike: a flat stretch is travel the value cannot
    // tell apart, so a knob could not find its way out of it. It stays the caller's:
    // the range keeps the pointer.
    const float* anchors;
    int anchorCount;
    // Reads the table from its far end, so travel 0 is anchors[anchorCount - 1]: a Q
    // knob whose table rises from broad to narrow but whose knob turns the other way.
    bool reversed;

    // Spelled out rather than left to aggregate initialisation, which a C++11 consumer
    // cannot use on a struct carrying default member initialisers.
    constexpr Range(float rangeStart = 0.0f, float rangeEnd = 1.0f, float rangeSkew = 1.0f)
        : start(rangeStart), end(rangeEnd), skew(rangeSkew), interval(0.0f), anchors(nullptr),
          anchorCount(0), reversed(false) {}

    static Range withMidPoint(float start, float end, float valueAtCentre) noexcept;
    // `start` and `end` become the values at the two ends of the travel.
    static Range withAnchors(const float* anchors, int count, bool reversed = false) noexcept;
    // This range, snapping to `step`.
    Range withInterval(float step) const noexcept;

    float toNorm(float value) const noexcept;
    // Continuous: the value at a travel, before any snapping.
    float fromNorm(float norm) const noexcept;
    // The nearest value the range allows: on the interval, and between its ends. Past
    // the last step inside the range a value rests on that step, so the upper end is
    // reachable only when the interval divides the span. A range without an interval
    // only clamps.
    float snap(float value) const noexcept;
};

/**
   Peak-meter ballistics for the UI side: instant attack, exponential release and a
   peak hold that decays. Driven per frame, told how many frames make up one tick of
   the rate the meter source actually writes at.
 */
struct MeterBallistics {
    float displayed = -100.0f;
    float peakHold = -100.0f;
    int peakHoldFrames = 0;

    void tick(float incomingDb, float framesPerSourceTick) noexcept;
    void reset() noexcept;
};

// --------------------------------------------------------------------------------------------------------------------

/**
   Every colour the set draws with. The defaults are the Dusk console palette; a
   consumer overwrites the members it wants and passes the whole struct per frame.
 */
struct Theme {
    ImU32 panelFill = IM_COL32(0x1a, 0x1a, 0x1c, 0xff);
    ImU32 panelBorder = IM_COL32(0x2a, 0x2a, 0x2e, 0xff);
    ImU32 background = IM_COL32(0x12, 0x12, 0x14, 0xff);

    ImU32 knobFill = IM_COL32(0xe0, 0xe0, 0xe4, 0xff);
    ImU32 knobOutline = IM_COL32(0x40, 0x40, 0x48, 0xff);
    ImU32 knobTick = IM_COL32(0xc8, 0xc8, 0xd2, 0xff);
    ImU32 knobPointer = IM_COL32(0xff, 0xff, 0xff, 0xff);
    ImU32 knobPointerShadow = IM_COL32(0x0c, 0x0c, 0x0e, 0xff);

    ImU32 textDim = IM_COL32(0x8e, 0x92, 0x98, 0xff);
    ImU32 textValue = IM_COL32(0xd8, 0xd8, 0xd8, 0xff);
    ImU32 textBright = IM_COL32(0xff, 0xff, 0xff, 0xff);
    ImU32 textOn = IM_COL32(0x12, 0x12, 0x14, 0xff);
    ImU32 textBypassed = IM_COL32(0x77, 0x77, 0x7f, 0xff);

    ImU32 buttonOff = IM_COL32(0x20, 0x20, 0x24, 0xff);
    ImU32 buttonPanel = IM_COL32(0x22, 0x22, 0x26, 0xff);

    // The one colour every lamp and switch lights when it means "in circuit", whatever
    // the section's own colour.
    ImU32 lampOn = IM_COL32(0x60, 0xd0, 0x60, 0xff);
    // A toggle plate's cap while it stands up, off.
    ImU32 plateFace = IM_COL32(0x5a, 0x60, 0x5c, 0xff);

    ImU32 pillFill = IM_COL32(0x20, 0x20, 0x24, 0xff);
    ImU32 pillBorder = IM_COL32(0x55, 0x55, 0x5c, 0xff);
    ImU32 pillDivider = IM_COL32(0x4a, 0x4a, 0x50, 0xff);
    // A bypassed header's label with no pill behind it, on the section's own colour,
    // where textBypassed is too dark to read.
    ImU32 pillTextBare = IM_COL32(0x9a, 0x9a, 0xa2, 0xff);
    ImU32 ledRing = IM_COL32(0x09, 0x09, 0x0b, 0xff);
    ImU32 ledOff = IM_COL32(0x29, 0x29, 0x2e, 0xff);

    ImU32 meterBack = IM_COL32(0x06, 0x06, 0x08, 0xff);
    ImU32 meterBorder = IM_COL32(0x2a, 0x2a, 0x30, 0xff);
    ImU32 meterSegment = IM_COL32(0x02, 0x02, 0x03, 0xff);
    ImU32 meterLow = IM_COL32(0x20, 0xd0, 0x40, 0xff);
    ImU32 meterMid = IM_COL32(0xf0, 0xe0, 0x20, 0xff);
    ImU32 meterHigh = IM_COL32(0xff, 0x20, 0x20, 0xff);
    ImU32 peakTick = IM_COL32(0xf0, 0xf0, 0xf0, 0xff);
    ImU32 peakTickHot = IM_COL32(0xff, 0x80, 0x80, 0xff);

    ImU32 trackFill = IM_COL32(0x0a, 0x0a, 0x0c, 0xff);
    ImU32 trackBorder = IM_COL32(0x2a, 0x2a, 0x2e, 0xff);
    ImU32 capTop = IM_COL32(0xe2, 0xdc, 0xcb, 0xff);
    ImU32 capUpper = IM_COL32(0xcf, 0xc8, 0xb8, 0xff);
    ImU32 capMid = IM_COL32(0x9d, 0x95, 0x8a, 0xff);
    ImU32 capBottom = IM_COL32(0xb8, 0xb0, 0xa0, 0xff);
    ImU32 capGroove = IM_COL32(0x20, 0x20, 0x18, 0xff);
    ImU32 capRim = IM_COL32(0x0a, 0x0a, 0x0a, 0xff);
    ImU32 tickLabel = IM_COL32(0xb8, 0xb8, 0xc0, 0xff);

    ImU32 grBack = IM_COL32(0x14, 0x14, 0x18, 0xff);
    ImU32 grLow = IM_COL32(0xd9, 0xa8, 0x7d, 0xff);
    ImU32 grHigh = IM_COL32(0xc9, 0x53, 0x53, 0xff);
    ImU32 grHandle = IM_COL32(0xd0, 0x90, 0x60, 0xff);

    ImU32 bubbleFill = IM_COL32(0x0e, 0x0e, 0x10, 0xf2);
    ImU32 bubbleBorder = IM_COL32(0x80, 0x80, 0x8c, 0xff);
    ImU32 bubbleText = IM_COL32(0xff, 0xff, 0xff, 0xff);

    ImU32 fieldFill = IM_COL32(0x20, 0x20, 0x24, 0xff);
    ImU32 fieldText = IM_COL32(0xff, 0xff, 0xff, 0xff);
};

/**
   One face per design size rather than one scaled face: an 8 pt column header is
   unreadable when it is a scaled 13 pt atlas entry.
 */
struct Fonts {
    ImFont* caption = nullptr;   // column headers
    ImFont* label = nullptr;     // control captions and value readouts
    ImFont* pill = nullptr;      // module headers and button labels
    ImFont* band = nullptr;      // section labels and fader ticks
    ImFont* title = nullptr;     // strip and preset names
    ImFont* value = nullptr;     // numeric readouts
    ImFont* valueLarge = nullptr; // the primary readout of a view
    ImFont* textEntry = nullptr; // anything a user types into

    // The bold cut of the roles a console sets bold. Without a bold TTF each one is the
    // regular face of its role, so a caller can always draw with it.
    ImFont* captionBold = nullptr;
    ImFont* labelBold = nullptr;
    ImFont* pillBold = nullptr;
    ImFont* titleBold = nullptr;
    ImFont* valueBold = nullptr;
};

struct FontSizes {
    float caption = 8.0f;
    float label = 9.0f;
    float pill = 10.5f;
    float band = 12.0f;
    float title = 13.0f;
    float value = 11.0f;
    float valueLarge = 14.0f;
    float textEntry = 13.0f;

    float captionBold = 8.0f;
    float labelBold = 9.0f;
    float pillBold = 10.5f;
    float titleBold = 13.0f;
    float valueBold = 11.0f;
};

/**
   The glyph set the widgets themselves draw: Latin-1 plus the marks a console shows by
   name - the fader's infinity, the phase symbol, the degree sign, arrows, triangles and
   the accidentals. Dear ImGui bakes glyphs at atlas build time, so a mark that is not
   declared is silently dropped rather than substituted, and a face pays for every mark
   it bakes whether or not anything draws it.
 */
const ImWchar* consoleGlyphRanges() noexcept;

/**
   The glyph set for anything a user types into: the console set plus Greek, Cyrillic,
   Hebrew, Arabic, Devanagari, currency, CJK punctuation and kana. Baked for the text
   entry face alone, because the cost is per face and the console faces never show a
   name a user typed.
 */
const ImWchar* textEntryGlyphRanges() noexcept;

/**
   Bake one face per design size from a single TTF. The data is not copied, so it must
   outlive the atlas. Call before ImFontAtlas::Build().
 */
Fonts buildFonts(ImFontAtlas& atlas, const void* ttfData, int ttfDataSize,
                 float scale, const FontSizes& sizes = FontSizes());

/**
   The same faces, and the bold roles baked from `boldTtfData` with the console glyphs.
   They come after the regular console faces and before the text entry face, which stays
   the last face added. Null bold data bakes exactly what the overload above does.
 */
Fonts buildFonts(ImFontAtlas& atlas, const void* ttfData, int ttfDataSize,
                 const void* boldTtfData, int boldTtfDataSize,
                 float scale, const FontSizes& sizes = FontSizes());

// --------------------------------------------------------------------------------------------------------------------

/**
   The pre-rendered knob dome.

   A dome drawn as concentric circles costs about a thousand vertices, and a console
   strip carries twenty-one knobs. Three tinted quads carry the same picture in twelve:
   the body (multiplied by the knob's own colour, so its rim and drop shadow bake in as
   black), the sheen (white) and the pointer ticks. Only the pointer itself is still
   drawn per frame, because it turns.

   The layers live in three custom rectangles inside the font atlas, so they share the
   font texture and add no draw call of their own.
 */
class KnobAtlas
{
public:
    /**
       Reserve the three rectangles. Call before ImFontAtlas::Build().
       @param pixels the baked dome size; 128 is enough for a knob drawn at 64 px.
     */
    void reserve(ImFontAtlas& atlas, int pixels = 128);

    /**
       Rasterise into the built atlas. Call after ImFontAtlas::Build() and before the
       renderer uploads the texture, since it writes into the atlas pixel buffer.
       @note An atlas rebuilt for a new scale needs both calls again: ImFontAtlas::Clear()
             drops the custom rectangles along with the fonts, and until they are back the
             knob quietly falls back to drawing its dome.
     */
    void rasterise(ImFontAtlas& atlas);

    enum Layer {
        body = 0,  // tinted by the knob colour; rim and drop shadow bake in as black
        sheen = 1, // white
        ticks = 2, // tinted by Theme::knobTick
        layerCount = 3
    };

    bool ready() const noexcept;
    ImTextureID textureId() const noexcept;
    ImVec2 uvMin(Layer layer) const noexcept { return uv[layer][0]; }
    ImVec2 uvMax(Layer layer) const noexcept { return uv[layer][1]; }

    // How far past the dome radius the baked image reaches, drop shadow included.
    static constexpr float kExtent = 1.35f;

private:
    const ImFontAtlas* source = nullptr;
    ImVec2 uv[layerCount][2] = {};
    int rects[layerCount] = { -1, -1, -1 };
    int size = 0;
};

// --------------------------------------------------------------------------------------------------------------------

/**
   Which control owns the pointer. One per view: two knobs in different views can be
   dragged by two pointers, two knobs in the same view cannot.
 */
struct DragState {
    ImGuiID active = 0;
    float startValue = 0.0f;
    ImVec2 bubbleAt {};
    char bubbleText[32] = {};

    // Where the gesture has carried the control, as travel. Accumulated frame by frame,
    // so pressing or letting go of the fine modifier part way changes the rate without
    // moving the value, and not clamped, so a knob dragged past its end comes back only
    // once the pointer does.
    float travel = 0.0f;
    bool moved = false;     // the pointer has moved since the press
    bool relative = false;  // a fader following the pointer's movement, not its position
    bool resetOnly = false; // the press was a reset; the rest of the gesture does nothing
};

/**
   The one readout in a view that is being typed into. One per view, like DragState: a
   view edits one value at a time.
 */
struct EntryState {
    ImGuiID editing = 0;
    int lastFrame = -1;  // the ImGui frame the field was last drawn in
    bool focus = false;  // the field asks for the keyboard on its next frame
    bool edited = false; // something has been typed since the field opened
    char text[64] = {};
};

/**
   Everything a widget needs that is not its own geometry. Rebuilt per frame; cheap to
   copy, and `emit` is the only member a caller flips mid-frame.
 */
struct Context {
    ImDrawList* dl = nullptr;
    const Theme* theme = nullptr;
    const Fonts* fonts = nullptr;
    const KnobAtlas* knobAtlas = nullptr; // null falls back to the vector dome
    // Null leaves a knob the wheel and the reset, and a fader following the pointer while it
    // is held, with no fine drag and no bubble.
    DragState* drag = nullptr;
    EntryState* entry = nullptr; // null leaves valueEntry() a plain readout
    float scale = 1.0f;

    // Counts what the frame submitted, so a view can report its own cost.
    int widgets = 0;
    // Set by textField(); read by shortcutsAvailable().
    bool textFieldOpen = false;

    float s(float value) const noexcept { return value * scale; }
};

/**
   The shortcut routing rule, settled once for every Dusk view.

   `io.WantCaptureKeyboard` cannot answer this: the ImGui bridge turns keyboard
   navigation on unconditionally, which pins that flag true whether or not anything
   would consume the key. A shortcut layer may take a key when no text field is open,
   no item is active, and no modal is up.

   The window's keyboard focus follows the narrower io.WantTextInput instead, through
   ImGuiWidget::wantsKeyboardFocus(): textField() is an ImGui InputText, so the editor
   holds the keyboard exactly while one is being edited, and hands it back to the host
   (CLAP and VST2 on Windows) otherwise.
 */
bool shortcutsAvailable(const Context& ctx);

// --------------------------------------------------------------------------------------------------------------------
// primitives

enum class Align { left, centre, right };

void text(const Context& ctx, ImFont* font, float size, ImVec2 at, float width,
          ImU32 colour, const char* str, Align align = Align::centre);

void panel(const Context& ctx, ImVec2 tl, ImVec2 br, ImU32 fill, ImU32 border,
           float borderAlpha, float rounding, float thickness);

// The interaction half of a widget the caller draws itself: submits the rectangle to
// ImGui and answers whether the pointer is over it. Everything ImGui knows about the
// item - active, clicked, double-clicked - is available through the usual IsItemXXX
// calls until the next widget is submitted.
bool hitArea(Context& ctx, const char* id, ImVec2 tl, ImVec2 br);

// The dome on its own, for a view that wants the picture without the interaction.
void drawKnobDome(const Context& ctx, ImVec2 centre, float radius, float norm, ImU32 fill);

/**
   Geometry a view draws the same way frame after frame, such as a dial's ring or a meter's
   scale, recorded once and copied into the draw list after that.

   draw() records when nothing is recorded yet or `key` differs from the key the recording
   was made under: `record(ctx, at)` draws through ctx.dl as it would at `at`, and must
   neither change the clip rectangle nor draw with another texture. Each draw() then adds
   the recorded vertices to ctx.dl at `origin`: a copy in place of tessellating the paths
   and laying out the text again. The recording is made at the fraction of a pixel
   `origin` sits at and moved by whole pixels, so text, which starts on a whole pixel,
   lands where drawing it directly would put it; that fraction, the draw list's texture
   and the font atlas's white pixel are part of the key, so another window or a rebuilt
   atlas records anew.
 */
class GeometryStamp
{
public:
    template <typename Record>
    void draw(Context& ctx, const ImVec2 origin, const std::uint64_t key, Record&& record)
    {
        const ImVec2 whole(std::floor(origin.x), std::floor(origin.y));
        const ImVec2 phase(origin.x - whole.x, origin.y - whole.y);
        const std::uint64_t full = withAtlas(ctx, key, phase);
        if (!recorded || full != recordedKey)
        {
            ImDrawList* const target = begin(ctx);
            record(ctx, phase);
            end(ctx, target, full);
        }
        if (direct)
            record(ctx, origin);
        else
            replay(*ctx.dl, whole);
    }

    // True when the recording drawn at `origin` was made under `key`, for a view that keeps
    // a few stamps.
    bool holds(const Context& ctx, ImVec2 origin, std::uint64_t key) const noexcept;

    // A key from the numbers the geometry depends on.
    static std::uint64_t keyOf(std::initializer_list<float> values) noexcept;

private:
    static std::uint64_t withAtlas(const Context& ctx, std::uint64_t key, ImVec2 phase) noexcept;
    ImDrawList* begin(Context& ctx);
    void end(Context& ctx, ImDrawList* target, std::uint64_t key);
    void replay(ImDrawList& dl, ImVec2 origin) const;

    std::unique_ptr<ImDrawList> scratch;
    ImVector<ImDrawVert> vertices;
    ImVector<ImDrawIdx> indices;
    ImTextureID texture {};
    std::uint64_t recordedKey = 0;
    bool recorded = false;
    bool direct = false; // a recording too large to copy as one block
};

// --------------------------------------------------------------------------------------------------------------------
// widgets

struct KnobStyle {
    ImU32 fill = 0;    // 0 takes Theme::knobFill
    ImU32 outline = 0; // 0 draws no extra ring
    const char* caption = nullptr;
    const char* value = nullptr;
    // Travel in design pixels for a full sweep. Shift, Ctrl or Cmd held turns the drag
    // fine: a full sweep then takes four times as far. On macOS Dear ImGui turns a
    // Ctrl+click into a right-click, so a drag there goes fine with Shift or Cmd.
    float dragTravel = 140.0f;
    // Travel per wheel notch. On a range with an interval each whole notch moves at least one step.
    float wheelStep = 0.02f;
    bool bubble = true; // float the value beside the pointer while dragging
};

/**
   What a knob or fader did this frame. A double-click, or a click with Alt and no other
   modifier, puts the value back to its default and sets `reset`: a caller that treats
   a reset apart from a turn, such as not engaging a section a knob belongs to, reads
   it. `changed` still says whether the value moved.
 */
struct KnobResult {
    float value = 0.0f;
    bool changed = false;
    bool dragging = false;
    bool hovered = false;
    bool reset = false;
    bool rightClicked = false; // pressed and let go over the knob, for a menu such as MIDI learn
};

KnobResult knob(Context& ctx, const char* id, ImVec2 centre, float radius, float value,
                const Range& range, float defaultValue, const KnobStyle& style = KnobStyle());

struct FaderTick {
    float value;
    const char* label;
};

// +6 dB to -inf, the scale a Dusk channel fader is printed with.
const FaderTick* decibelFaderTicks(int& count) noexcept;

struct FaderStyle {
    const FaderTick* ticks = nullptr; // null takes decibelFaderTicks()
    int tickCount = 0;
    // Absolute x the gutter labels are right-aligned from; ignored when off.
    float gutterLeft = 0.0f;
    bool gutter = true;
    float trackInset = 18.0f; // design pixels of travel trimmed at each end
    float capWidth = 20.0f;
    float capHeight = 36.0f;
    bool bubble = true;
    const char* valueText = nullptr; // null formats the value as decibels
};

// As KnobResult. A press puts the cap under the pointer, unless Shift, Ctrl or Cmd is
// held: then the cap stays where it is and follows the pointer's movement at a quarter
// of the rate, and once a drag has gone fine it stays relative until release.
struct FaderResult {
    float value = 0.0f;
    bool changed = false;
    bool dragging = false;
    bool hovered = false;
    bool reset = false;
    bool rightClicked = false;
};

FaderResult fader(Context& ctx, const char* id, ImVec2 tl, ImVec2 br, float value,
                  const Range& range, float defaultValue,
                  const FaderStyle& style = FaderStyle());

struct MeterStyle {
    const Range* scale = nullptr; // null takes the fader range
    float midDb = -5.0f;          // green above this
    float hotDb = 5.0f;           // red above this
    bool segments = true;
    bool glow = true;
};

// Split so a view that caches its static geometry can keep the well and its segment
// grid in the cache and redraw only the bar, which is the only part that moves.
void meterBackground(const Context& ctx, ImVec2 tl, ImVec2 br,
                     const MeterStyle& style = MeterStyle());
void meterBar(const Context& ctx, ImVec2 tl, ImVec2 br, float db, float peakDb,
              const MeterStyle& style = MeterStyle());
void meter(const Context& ctx, ImVec2 tl, ImVec2 br, float db, float peakDb,
           const MeterStyle& style = MeterStyle());

struct GainReductionStyle {
    const Range* scale = nullptr; // for the threshold handle; null takes the fader range
    float floorDb = -24.0f;
    int segments = 24;
    bool handle = false;
    float handleWidth = 8.0f;
    float handleMinDb = -60.0f;
    float handleMaxDb = 0.0f;
};

struct GainReductionResult {
    float threshold = 0.0f;
    bool changed = false;
};

GainReductionResult gainReduction(Context& ctx, const char* id, ImVec2 tl, ImVec2 br,
                                  float reductionDb, float threshold,
                                  const GainReductionStyle& style = GainReductionStyle());

// --------------------------------------------------------------------------------------------------------------------
// the analogue needle meter

/**
   How a value maps to needle deflection, which is the one thing a printed meter face
   never states and every meter gets wrong differently.
 */
enum class NeedleLaw {
    // Deflection is linear in the value. A gain-reduction meter, a percentage scale, a
    // VU face whose endpoints are already expressed as deflection.
    linear,
    // Deflection is linear in signal amplitude while the scale is printed in decibels,
    // which is what gives a broadcast VU its crowded left end and open right end:
    // deflection = 10^((value - maxValue) / 20), so maxValue is full-scale deflection.
    amplitude,
};

/**
   One mark on the face. A tick with no label draws the line alone.
 */
struct NeedleTick {
    float value;
    const char* label;
    bool major;
};

/**
   A second row of numbers nearer the pivot, the way a VU face carries a percentage row
   under its decibel row. Positions are deflections, 0 at the left stop and 1 at the
   right, because the second row is a different unit spread over the same travel.
 */
struct NeedleInnerTick {
    float deflection;
    const char* label;
};

/**
   The face as data: where the needle can point, what is printed on it, and where the
   red zone starts. Everything a caller has to change to turn a VU into a
   gain-reduction meter lives here rather than in the drawing code.

   The endpoints may be inverted -- minValue 20, maxValue 0 gives the gain-reduction
   meter that rests at full right and swings left as it works.
 */
struct NeedleScale {
    const NeedleTick* ticks = nullptr;
    int tickCount = 0;
    const NeedleInnerTick* innerTicks = nullptr;
    int innerTickCount = 0;

    float minValue = 0.0f; // deflection 0 for the linear law
    float maxValue = 1.0f; // deflection 1, and the amplitude law's full-scale reference
    // Where the red zone begins, in scale units. Outside the endpoints draws none.
    float redFrom = 0.0f;
    bool red = false;

    NeedleLaw law = NeedleLaw::linear;
    // Takes over from `law` when set: value in, deflection 0..1 out.
    float (*customLaw)(float value, const NeedleScale& scale) = nullptr;
};

// Where the needle sits for a value, clamped to the travel. Public because the
// ballistics are the caller's: a meter is smoothed in deflection, not in its own units,
// or the smoothing changes shape along the scale.
float needleDeflection(const NeedleScale& scale, float value) noexcept;

/**
   The cosmetic pole in front of a needle. Not a meter ballistic: the 300 ms VU
   integration belongs in the DSP, and this only stops the needle stepping once per
   frame when the source updates more slowly than the display.
 */
struct NeedleBallistics {
    float deflection = 0.0f;

    void tick(float targetDeflection, float deltaSeconds, float tauSeconds = 0.025f) noexcept;
    void reset() noexcept;
};

/**
   How a face is built: its proportions, where its numbers sit and how it is finished.
 */
enum class NeedleFace {
    // The arc nearly fills the face and the numbers sit inside it.
    plain,
    // The console's warm-cream VU: a shallow arc fitted to leave room for numbers above
    // ticks that rise from a baseline arc, a radial cream finish with an aged vignette,
    // a two-tone bezel and convex glass.
    console,
    // A tape machine's meter in a shallow window: the arc stretched to the window's
    // width, numbers inside it, and a brass frame.
    tapeMachine,
};

// What sits on the pivot. Drawn over the needles, so their bases tuck under it.
enum class NeedleHub {
    mound,  // a dark mound with a pivot dot
    chrome, // a chrome dome under the needles and a chrome cap over their bases
    pin,    // a small cap, for a meter too shallow for a dome
};

struct NeedleMeterStyle {
    NeedleFace kind = NeedleFace::plain;
    NeedleHub hub = NeedleHub::mound;

    ImU32 face = 0;       // 0 takes the aged-cream face; the lit centre of a console face
    ImU32 faceShade = 0;  // the bottom of the face gradient, the rim of a console face;
                          // 0 derives it from `face`
    ImU32 ink = 0;        // ticks, numbers, legends
    ImU32 accent = 0;     // the red zone, its ticks and its numbers
    ImU32 needle = 0;     // 0 takes `ink`
    ImU32 secondNeedle = 0; // the needle behind, in a two-needle reading; 0 takes oxblood
    ImU32 bezel = 0;      // the housing; 0 draws the face alone
    ImU32 bezelInner = 0; // a console or tape bezel's inner lip; 0 lightens `bezel`
    ImU32 innerInk = 0;   // the second tick row and the sublegend; 0 fades `ink`

    const char* legend = nullptr;    // "VU"
    const char* sublegend = nullptr; // channel tag, "GAIN REDUCTION"
    const char* leftMark = nullptr;  // the corner marks a VU face carries
    const char* rightMark = nullptr;

    // The plain face's type sizes. A console or tape face sizes its print from its dial.
    ImFont* font = nullptr;   // null takes Fonts::caption
    float labelSize = 10.0f;
    float innerLabelSize = 8.5f;
    float legendSize = 11.0f;

    // Needle travel, in degrees either side of straight up.
    float startAngle = -50.0f;
    float endAngle = 50.0f;

    float bezelInset = 7.0f;
    float rounding = 3.0f;
    bool arc = true;   // the arc the ticks stand on
    bool glass = true; // the reflection across the face

    // The PEAK lamp in the face's top-right corner, lit by NeedleReading::peak.
    bool peakLed = false;
    // A meter narrower than this, in design pixels, drops its numbers, inner row, legend
    // and sublegend and keeps its ticks, so a narrow strip's meter does not print
    // numbers over each other. 0 always prints them.
    float labelMinWidth = 0.0f;
    ImFont* legendFont = nullptr; // the legend and sublegend; null takes `font`
};

/**
   What a meter shows this frame. One needle, or two on one face, a stereo pair: the
   second is drawn first, so the first reads on top where they meet.
 */
struct NeedleReading {
    float deflection = 0.0f;
    float second = 0.0f;
    bool hasSecond = false;
    bool peak = false; // lights the PEAK lamp of a face that has one
};

// The face, the scale and the needle. Display only, so it takes no id and no Context
// mutation: pass the deflection, which is what the ballistics produce.
void needleMeter(const Context& ctx, ImVec2 tl, ImVec2 br, float deflection,
                 const NeedleScale& scale,
                 const NeedleMeterStyle& style = NeedleMeterStyle());
void needleMeter(const Context& ctx, ImVec2 tl, ImVec2 br, const NeedleReading& reading,
                 const NeedleScale& scale,
                 const NeedleMeterStyle& style = NeedleMeterStyle());

// -20 to +3 VU with the red zone from 0, the broadcast face and its amplitude law.
const NeedleScale& broadcastVuScale() noexcept;
// The percentage row a broadcast VU carries under its decibel row, 0 to 100.
const NeedleInnerTick* broadcastVuPercentTicks(int& count) noexcept;
// 20 dB of gain reduction down to 0, resting at full right, linear in decibels.
const NeedleScale& gainReductionScale() noexcept;

// The console's VU, -20 to +3 with the red zone from 0, at the spacing its face is
// printed with: wide below -10, tight from -3 to 0, and the red zone a third of the
// sweep. The values are VU, so 0 is whatever reference level the caller meters against.
const NeedleScale& consoleVuScale() noexcept;
// Its warm-cream face: the two-tone brown bezel, black print with the red zone in red,
// "VU" over "OUTPUT LEVEL", a chrome hub, the PEAK lamp, and the numbers dropped below
// 88 design pixels wide. Needles black and oxblood.
NeedleMeterStyle consoleVuStyle() noexcept;
// Tape Machine 2's meter: -20 to +3 on the broadcast amplitude law, with fewer numbers
// than a broadcast face so its low end reads in a shallow window.
const NeedleScale& tapeMachineVuScale() noexcept;
// Its brass-framed ivory face with "VU", corner marks, a pin hub and no glass.
NeedleMeterStyle tapeMachineVuStyle() noexcept;

// --------------------------------------------------------------------------------------------------------------------

// Where a module header leaves room for a small meter, which the caller draws.
enum class PillMeter {
    none,
    right, // at the right end of the label half, the label centred in what is left
    below, // under a header row, across the pill: for a pill too narrow for one row
};

struct PillStyle {
    // False draws no fill, border or divider: a header inside a section's own box reads
    // as part of that section rather than as a box in a box. A header standing alone
    // keeps its pill.
    bool framed = true;
    PillMeter meter = PillMeter::none;
    float meterWidth = 0.0f;    // PillMeter::right, in design pixels; 0 sizes it from the pill
    float headerHeight = 16.0f; // PillMeter::below: the LED and label row
    ImU32 onText = 0;  // 0 takes Theme::textBright
    ImU32 offText = 0; // 0 takes Theme::textBypassed framed, Theme::pillTextBare bare
    ImFont* font = nullptr; // the label's face; null takes Fonts::pill
};

struct PillResult {
    bool toggled = false;      // the LED half was clicked
    bool labelClicked = false; // the label half was clicked
    bool rightClicked = false; // pressed and let go anywhere over the pill, for the section's menu
    bool hovered = false;
    ImVec2 labelAt {};         // where a menu opened by the label half belongs
    // The meter slot PillStyle asked for; empty, both corners at the pill's top left,
    // when it asked for none.
    ImVec2 meterTl {};
    ImVec2 meterBr {};
};

// The module header: an LED that engages the section, and a label that opens its menu.
// A click is pressed and let go on the same half. An accent of 0 lights the LED in
// Theme::lampOn.
PillResult modulePill(Context& ctx, const char* id, ImVec2 tl, ImVec2 br, const char* label,
                      bool engaged, ImU32 accent, const PillStyle& style = PillStyle());

struct ButtonStyle {
    ImU32 offFill = 0; // 0 takes Theme::buttonOff
    ImU32 onFill = 0;  // 0 takes Theme::textBright
    ImU32 offText = 0; // 0 takes Theme::textDim
    ImU32 onText = 0;  // 0 takes Theme::textOn
    ImFont* font = nullptr; // null takes Fonts::pill
    float fontSize = 10.0f;
    float rounding = 2.0f;
    bool border = true;
};

// A click, either button, is pressed and let go over the same control, so a press that
// began on another control and was dragged here is not one.
struct ButtonResult {
    bool clicked = false;
    bool rightClicked = false;
    bool hovered = false;
};

ButtonResult textButton(Context& ctx, const char* id, ImVec2 tl, ImVec2 br, const char* label,
                        bool on, const ButtonStyle& style = ButtonStyle());

/**
   A latching switch cap. Off, it stands raised: lit along its top and left edges, with
   its shadow below it and a neutral grey legend. On, it sits recessed and lit: the cap
   takes the lamp colour under a shadow from the bezel, its edges lit from below, and the
   legend goes dark on it.
 */
struct TogglePlateStyle {
    ImU32 face = 0;    // the cap when off; 0 takes Theme::plateFace
    ImU32 lit = 0;     // the cap when on; 0 takes Theme::lampOn, the colour that means "in"
    ImU32 offText = 0; // 0 takes Theme::textValue
    ImU32 onText = 0;  // 0 takes Theme::textOn
    ImFont* font = nullptr; // null takes Fonts::pill
    float fontSize = 9.0f;
    float rounding = 2.0f;
};

ButtonResult togglePlate(Context& ctx, const char* id, ImVec2 tl, ImVec2 br, const char* label,
                         bool on, const TogglePlateStyle& style = TogglePlateStyle());

/**
   A hardware latching button bank: a row or column of rectangular buttons of which
   exactly one is down, which is the control every Dusk faceplate had been
   re-implementing by hand.
 */
enum class BankOrientation { vertical, horizontal };

// Where each button's label sits, on the cross axis of the bank. `before` is left of a
// column and above a row; `after` is right of a column and below a row. Both carve
// `labelGutter` design pixels off that side of the box, so the buttons keep the rest.
enum class BankLabelSide { inside, before, after };

// How the selected button reads. `tab` lights a strip along its leading edge, the way a
// backlit ratio bank does; `pressed` inverts its bevel so the button looks pushed in.
enum class BankActiveStyle { tab, pressed };

struct ButtonBankStyle {
    BankOrientation orientation = BankOrientation::vertical;
    BankLabelSide labelSide = BankLabelSide::before;
    BankActiveStyle activeStyle = BankActiveStyle::tab;

    ImU32 face = 0;        // 0 takes Theme::buttonOff
    ImU32 faceActive = 0;  // 0 darkens `face`
    ImU32 border = 0;      // 0 takes Theme::pillBorder
    ImU32 tab = 0;         // the lit strip; 0 takes Theme::grHandle
    ImU32 label = 0;       // 0 takes Theme::textDim
    ImU32 labelActive = 0; // 0 takes Theme::textBright
    ImU32 caption = 0;     // 0 takes Theme::textDim

    ImFont* font = nullptr; // null takes Fonts::caption
    float fontSize = 8.0f;
    float captionSize = 8.5f;
    const char* captionText = nullptr; // drawn centred above the bank

    float gap = 3.0f;         // between buttons, along the bank axis
    float labelGutter = 26.0f;
    float labelGap = 4.0f;
    float rounding = 1.5f;
    bool shadow = true;

    // Visual position to option index, for a bank printed in an order the parameter is
    // not: a ratio column reading 20, 12, 8, 4, ALL over choices 0..4. Null is identity,
    // and the result is always an option index whichever way the face is printed.
    const int* order = nullptr;
};

struct ButtonBankResult {
    int clicked = -1; // option index, -1 when nothing was clicked this frame
    int hovered = -1;
    bool changed = false; // clicked, and it was not already the selected option
};

ButtonBankResult buttonBank(Context& ctx, const char* id, ImVec2 tl, ImVec2 br,
                            const char* const* labels, int count, int selected,
                            const ButtonBankStyle& style = ButtonBankStyle());

// A floating readout beside the pointer. Drawn on the foreground list so a later strip
// cannot cover it.
void valueBubble(const Context& ctx, ImVec2 anchor, const char* str);

// Draws the bubble the frame's live drag asked for, if any, and ends a drag whose control
// Dear ImGui no longer holds, such as one that stopped being drawn while it was held. Call
// once per frame, after the last widget.
void drawDragBubble(Context& ctx);

struct TextFieldResult {
    bool committed = false; // Enter, or focus left the field
    bool cancelled = false; // Escape
    bool active = false;
};

// An in-place editable label. `buffer` is edited directly and stays the caller's.
TextFieldResult textField(Context& ctx, const char* id, ImVec2 tl, ImVec2 br, char* buffer,
                          std::size_t bufferSize, bool takeFocus);

/**
   How a readout's text and its value convert, both ways, supplied by the caller so the
   text a control shows and the text it accepts come from one place. Plain function
   pointers and a context pointer: nothing here allocates.
 */
struct ValueCodec {
    // Writes the text for a value. Only needed when valueEntry() is given no readout.
    void (*format)(float value, char* out, std::size_t size, void* user) = nullptr;
    // The value the text stands for; false when it stands for none.
    bool (*parse)(const char* text, float& value, void* user) = nullptr;
    void* user = nullptr;
};

struct ValueEntryStyle {
    ImFont* font = nullptr; // null takes Fonts::value
    float fontSize = 11.0f;
    ImU32 colour = 0;       // 0 takes Theme::textValue
    Align align = Align::centre;
    // Under 1, a readout wider than its box is set smaller to fit, down to this share of
    // fontSize. 1 always sets it at fontSize.
    float minFit = 1.0f;
};

struct ValueEntryResult {
    float value = 0.0f;
    bool changed = false;   // committed to a value other than the one passed in
    bool committed = false; // Enter, or focus left the field, with typed text that parsed
    bool cancelled = false; // Escape, or the field went undrawn for a frame
    bool editing = false;   // the field is open this frame
    bool hovered = false;
};

/**
   A readout that turns into a text field when clicked. Enter commits what was typed,
   through the codec's parser; text that does not parse leaves the value as it was;
   Escape cancels. The field opens holding the readout, all of it selected, and closes
   without a commit when nothing was typed, so a readout rounded for display does not
   round the value.

   `readout` is the text to show, which a caller that caches its value text passes so
   that nothing is formatted per frame; null formats `value` through the codec. Editing
   needs Context::entry and a parser; without either it stays a plain readout.
 */
ValueEntryResult valueEntry(Context& ctx, const char* id, ImVec2 tl, ImVec2 br, float value,
                            const char* readout, const ValueCodec& codec,
                            const ValueEntryStyle& style = ValueEntryStyle());

// --------------------------------------------------------------------------------------------------------------------
// formatting, shared so two views cannot disagree about what 8000 Hz reads as

void formatFrequency(char* out, std::size_t size, float hz);
void formatGain(char* out, std::size_t size, float db);
void formatDecibels(char* out, std::size_t size, float db, float minusInfinityAt = -89.95f);

} // namespace DuskWidgets
