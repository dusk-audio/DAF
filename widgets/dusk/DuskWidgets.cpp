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

#include "DuskWidgets.hpp"

// Angle-bracketed so a consumer that adds this directory with -isystem does not have to
// take Dear ImGui's own warnings with the widgets.
#include <DearImGui/imgui_internal.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace DuskWidgets {

// --------------------------------------------------------------------------------------------------------------------

static constexpr float kRotaryStart = -2.35619449f; // -135 degrees
static constexpr float kRotaryEnd = 2.35619449f;

// The dome's shading, as JUCE's Colour::brighter / ::darker amounts. Both the baked
// dome and the vector fallback derive their gradient from these two numbers, so the
// two paths cannot drift apart.
static constexpr float kDomeBrighten = 0.20f;
static constexpr float kDomeDarken = 0.40f;
// Where the light sits, in dome radii from the centre.
static constexpr float kDomeHighlightX = -0.45f;
static constexpr float kDomeHighlightY = -0.50f;
static constexpr float kDomeBodyRatio = 0.94f;   // dome radius as a fraction of the well
static constexpr float kDomeTickRadius = 1.027f; // pointer ticks, in dome radii
static constexpr float kDomeShadowRadius = 1.28f;

static float clamp01(float v) noexcept
{
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

// Exact inequality, spelled so a consumer building with -Wfloat-equal does not have to
// turn it off for the whole widget set.
static bool differs(const float a, const float b) noexcept
{
    return std::fabs(a - b) > 0.0f;
}

static bool isUnity(const float v) noexcept
{
    return ! differs(v, 1.0f);
}

static int channel(ImU32 colour, int shift) noexcept
{
    return (int) ((colour >> shift) & 0xff);
}

ImU32 withAlpha(const ImU32 colour, const float alpha) noexcept
{
    const int a = (int) (channel(colour, IM_COL32_A_SHIFT) * clamp01(alpha));
    return (colour & ~((ImU32) 0xff << IM_COL32_A_SHIFT)) | ((ImU32) a << IM_COL32_A_SHIFT);
}

ImU32 brighter(const ImU32 colour, const float amount) noexcept
{
    const float k = 1.0f / (1.0f + amount);
    const auto ch = [k](const int c) { return 255 - (int) ((255 - c) * k); };
    return IM_COL32(ch(channel(colour, IM_COL32_R_SHIFT)), ch(channel(colour, IM_COL32_G_SHIFT)),
                    ch(channel(colour, IM_COL32_B_SHIFT)), channel(colour, IM_COL32_A_SHIFT));
}

ImU32 darker(const ImU32 colour, const float amount) noexcept
{
    const float k = 1.0f / (1.0f + amount);
    const auto ch = [k](const int c) { return (int) (c * k); };
    return IM_COL32(ch(channel(colour, IM_COL32_R_SHIFT)), ch(channel(colour, IM_COL32_G_SHIFT)),
                    ch(channel(colour, IM_COL32_B_SHIFT)), channel(colour, IM_COL32_A_SHIFT));
}

ImU32 lerpColour(const ImU32 a, const ImU32 b, const float t) noexcept
{
    const auto ch = [a, b, t](const int shift) {
        const float x = (float) channel(a, shift);
        const float y = (float) channel(b, shift);
        return (int) (x + (y - x) * clamp01(t));
    };
    return IM_COL32(ch(IM_COL32_R_SHIFT), ch(IM_COL32_G_SHIFT), ch(IM_COL32_B_SHIFT),
                    ch(IM_COL32_A_SHIFT));
}

// --------------------------------------------------------------------------------------------------------------------

Range Range::withMidPoint(const float s, const float e, const float valueAtCentre) noexcept
{
    Range r { s, e, 1.0f };
    const float t = (valueAtCentre - s) / (e - s);
    if (t > 0.0f && t < 1.0f)
        r.skew = std::log(0.5f) / std::log(t);
    return r;
}

// clamp01 cannot stop a NaN - both of its comparisons are false for one - and a NaN
// position reaches the vertex buffer, where it is undefined at rasterisation. A range
// whose ends meet divides by zero, which a host that publishes placeholder parameter
// metadata hands over routinely, and a skew at or below zero sends pow out of [0,1].
// Anything that is not a drawable fraction becomes the bottom of the range here.
static float asFraction(const float v) noexcept
{
    return (v >= 0.0f && v <= 1.0f) ? v : 0.0f;
}

Range Range::withAnchors(const float* const table, const int count, const bool reverse) noexcept
{
    Range r;
    r.anchors = table;
    r.anchorCount = count;
    r.reversed = reverse;
    if (table != nullptr && count >= 2)
    {
        r.start = reverse ? table[count - 1] : table[0];
        r.end = reverse ? table[0] : table[count - 1];
    }
    return r;
}

Range Range::withInterval(const float step) const noexcept
{
    Range r = *this;
    r.interval = step > 0.0f ? step : 0.0f;
    return r;
}

// Where a value falls along the table, as a fractional anchor index. A value past either
// end rests on that end, the way a knob shows a value its travel does not reach.
static float anchorPosition(const float* const a, const int count, const float value) noexcept
{
    const int last = count - 1;
    // Flipping a falling table's sign turns every comparison into a rising one.
    const float sign = a[last] > a[0] ? 1.0f : -1.0f;
    const float u = sign * value;

    if (!(u > sign * a[0]))
        return 0.0f;
    if (!(u < sign * a[last]))
        return (float) last;

    // sign*a[lo] < u <= sign*a[hi] throughout, so the two anchors bracketing the value
    // differ and the first of a run of equal anchors wins.
    int lo = 0;
    int hi = last;
    while (hi - lo > 1)
    {
        const int mid = lo + (hi - lo) / 2;
        if (sign * a[mid] < u)
            lo = mid;
        else
            hi = mid;
    }
    return (float) lo + (value - a[lo]) / (a[hi] - a[lo]);
}

float Range::toNorm(const float value) const noexcept
{
    if (anchors != nullptr && anchorCount >= 2)
    {
        const float last = (float) (anchorCount - 1);
        const float x = anchorPosition(anchors, anchorCount, value);
        return asFraction((reversed ? last - x : x) / last);
    }

    const float span = end - start;
    const float raw = (span < 0.0f || span > 0.0f) ? (value - start) / span : 0.0f;
    const float c = clamp01(raw);
    return asFraction(isUnity(skew) ? c : std::pow(c, skew));
}

float Range::fromNorm(const float norm) const noexcept
{
    if (anchors != nullptr && anchorCount >= 2)
    {
        const int last = anchorCount - 1;
        const float turned = asFraction(clamp01(norm)) * (float) last;
        const float x = reversed ? (float) last - turned : turned;
        const int i = std::min(std::max((int) x, 0), last - 1);
        return anchors[i] + (x - (float) i) * (anchors[i + 1] - anchors[i]);
    }

    const float c = clamp01(norm);
    const float t = isUnity(skew) ? c : std::pow(c, 1.0f / skew);
    return start + (end - start) * asFraction(t);
}

// An interval of 0.1 is not 0.1 in binary, so 958 steps of it come to 95.8000014 rather
// than the 95.8 the readout shows; dividing by ten lands on the float nearest 95.8,
// which is what a user who typed it would compare against. Only an interval that is the
// float of 1/n takes that path, so 0.10005 keeps a grid of its own.
//
// The index stops at the last step inside the span, so a value past it rests on a grid
// point rather than on an end the grid does not reach. `slack` lets a span the interval
// divides keep its end, which the floats of the ends and the interval can put a hair short
// of a whole number of steps; it is no wider than that rounding, so an end that is off the
// grid by more stays off it.
static double halfFloatStep(const float x) noexcept
{
    const float a = std::fabs(x);
    return 0.5 * ((double) std::nextafter(a, FLT_MAX) - (double) a);
}

static double snapOffset(const double offset, const double step, const double span, const double slack) noexcept
{
    const double whole = std::floor(1.0 / step + 0.5);
    const bool reciprocal = whole >= 1.0 && ! differs((float) (1.0 / whole), (float) step);
    const double units = reciprocal ? offset * whole : offset / step;
    const double last = std::floor(reciprocal ? (span + slack) * whole : (span + slack) / step);
    const double index = std::min(last, std::max(0.0, std::floor(units + 0.5)));
    return reciprocal ? index / whole : index * step;
}

float Range::snap(const float value) const noexcept
{
    const float lo = std::min(start, end);
    const float hi = std::max(start, end);
    float v = value;
    if (interval > 0.0f)
    {
        // Each end is within half a float step of the value it stands for, and so is the
        // interval, whose error the span counts once per step.
        const double span = (double) hi - (double) lo;
        const double slack = halfFloatStep(lo) + halfFloatStep(hi) + span / (double) interval * halfFloatStep(interval);
        v = (float) ((double) lo + snapOffset((double) v - (double) lo, (double) interval, span, slack));
    }
    // max first, so a NaN, for which both comparisons are false, comes out as `lo`.
    return std::min(hi, std::max(lo, v));
}

static const Range& defaultFaderRange()
{
    static const Range r = Range::withMidPoint(-90.0f, 6.0f, -12.0f);
    return r;
}

// --------------------------------------------------------------------------------------------------------------------

void MeterBallistics::tick(float incomingDb, const float framesPerSourceTick) noexcept
{
    // A meter is fed by someone else's DSP, and one bad sample would latch for the life
    // of the UI: NaN fails the rising test below, so the decay folds it into displayed
    // for good, and an infinite peak never falls back. It reads as the signal stopping
    // rather than as a fault, because the bar clamps a NaN to silence.
    if (!(incomingDb > -1000.0f && incomingDb < 1000.0f))
        incomingDb = -100.0f;

    const float frames = framesPerSourceTick > 0.1f ? framesPerSourceTick : 1.0f;
    const float decay = 1.0f - std::pow(1.0f - 0.15f, 1.0f / frames);

    if (incomingDb > displayed)
        displayed = incomingDb;
    else
        displayed += (incomingDb - displayed) * decay;

    if (incomingDb >= peakHold)
    {
        peakHold = incomingDb;
        peakHoldFrames = (int) (18.0f * frames);
    }
    else if (peakHoldFrames > 0)
    {
        --peakHoldFrames;
    }
    else
    {
        peakHold = std::max(-100.0f, peakHold - 1.5f / frames);
    }
}

void MeterBallistics::reset() noexcept
{
    displayed = -100.0f;
    peakHold = -100.0f;
    peakHoldFrames = 0;
}

// --------------------------------------------------------------------------------------------------------------------

const ImWchar* consoleGlyphRanges() noexcept
{
    // Named rather than whole blocks: a face costs glyphs it bakes whether or not
    // anything draws them, and the drawing faces only ever show the marks below. A
    // view that needs another one adds it here, where every face picks it up.
    static const ImWchar ranges[] = {
        0x0020, 0x00ff, // Latin-1, which carries the phase and degree marks
        0x2013, 0x2014, // en and em dash
        0x2018, 0x201d, // typographic quotes
        0x2022, 0x2022, // bullet
        0x2026, 0x2026, // ellipsis
        0x2190, 0x2193, // arrows
        0x2212, 0x2212, // minus sign, an AUX send's off caption
        0x221e, 0x221e, // infinity, the fader's floor mark
        0x2264, 0x2265, // not greater / not less
        0x25b2, 0x25c4, // triangles, for transport and disclosure marks
        0x266d, 0x266f, // flat, natural and sharp, for chord names
        0
    };
    return ranges;
}

const ImWchar* textEntryGlyphRanges() noexcept
{
    static const ImWchar ranges[] = {
        0x0020, 0x024f, // Latin and its supplements
        0x0370, 0x052f, // Greek and Cyrillic
        0x0590, 0x06ff, // Hebrew and Arabic
        0x0900, 0x097f, // Devanagari
        0x2000, 0x22ff, // punctuation, arrows, maths
        0x20a0, 0x20cf, // currency
        0x2500, 0x25ff, // box drawing and geometric shapes
        0x3000, 0x30ff, // CJK punctuation and kana, where the face provides them
        0x3400, 0x4dbf, // CJK Unified Ideographs Extension A
        0x4e00, 0x9fff, // CJK Unified Ideographs
        0xac00, 0xd7af, // Hangul syllables
        0xff00, 0xffef, // full-width forms
        0
    };
    return ranges;
}

Fonts buildFonts(ImFontAtlas& atlas, const void* const ttfData, const int ttfDataSize,
                 const float scale, const FontSizes& sizes)
{
    return buildFonts(atlas, ttfData, ttfDataSize, nullptr, 0, scale, sizes);
}

Fonts buildFonts(ImFontAtlas& atlas, const void* const ttfData, const int ttfDataSize,
                 const void* const boldTtfData, const int boldTtfDataSize,
                 const float scale, const FontSizes& sizes)
{
    Fonts fonts;
    if (ttfData == nullptr || ttfDataSize <= 0)
        return fonts;

    ImFontConfig config;
    config.FontDataOwnedByAtlas = false;
    config.OversampleH = 2;
    config.OversampleV = 2;
    config.PixelSnapH = false;

    const auto addFrom = [&](const void* const data, const int dataSize, const float size,
                             const ImWchar* const ranges) {
        return atlas.AddFontFromMemoryTTF(const_cast<void*>(data), dataSize, size * scale, &config, ranges);
    };
    const auto add = [&](const float size, const ImWchar* const ranges) {
        return addFrom(ttfData, ttfDataSize, size, ranges);
    };

    const ImWchar* const console = consoleGlyphRanges();
    fonts.caption = add(sizes.caption, console);
    fonts.label = add(sizes.label, console);
    fonts.pill = add(sizes.pill, console);
    fonts.band = add(sizes.band, console);
    fonts.title = add(sizes.title, console);
    fonts.value = add(sizes.value, console);
    fonts.valueLarge = add(sizes.valueLarge, console);

    if (boldTtfData != nullptr && boldTtfDataSize > 0)
    {
        const auto bold = [&](const float size) {
            return addFrom(boldTtfData, boldTtfDataSize, size, console);
        };
        fonts.captionBold = bold(sizes.captionBold);
        fonts.labelBold = bold(sizes.labelBold);
        fonts.pillBold = bold(sizes.pillBold);
        fonts.titleBold = bold(sizes.titleBold);
        fonts.valueBold = bold(sizes.valueBold);
    }
    else
    {
        fonts.captionBold = fonts.caption;
        fonts.labelBold = fonts.label;
        fonts.pillBold = fonts.pill;
        fonts.titleBold = fonts.title;
        fonts.valueBold = fonts.value;
    }

    fonts.textEntry = add(sizes.textEntry, textEntryGlyphRanges());
    return fonts;
}

// --------------------------------------------------------------------------------------------------------------------
// the baked dome

// The largest dome parameter whose ring still covers this point. The rings march from
// the rim towards the highlight, each one smaller than the last, so the visible colour
// at a point is the one belonging to the last ring that reached it.
static float domeParameter(const float x, const float y) noexcept
{
    constexpr int kSteps = 192;
    for (int i = kSteps; i >= 0; --i)
    {
        const float t = (float) i / (float) kSteps;
        const float dx = x - kDomeHighlightX * t;
        const float dy = y - kDomeHighlightY * t;
        const float ringRadius = 1.0f - t * 0.92f;
        if (dx * dx + dy * dy <= ringRadius * ringRadius)
            return t;
    }
    return 0.0f;
}

static float coverage(const float distance, const float edge, const float texel) noexcept
{
    return clamp01(0.5f + (edge - distance) / std::max(1.0e-6f, texel));
}

void KnobAtlas::reserve(ImFontAtlas& atlas, const int pixels)
{
    size = std::max(16, pixels);
    source = nullptr;
    for (int layer = 0; layer < layerCount; ++layer)
        rects[layer] = atlas.AddCustomRectRegular(size, size);
}

void KnobAtlas::rasterise(ImFontAtlas& atlas)
{
    if (rects[0] < 0)
        return;

    unsigned char* pixels = nullptr;
    int width = 0, height = 0;
    atlas.GetTexDataAsRGBA32(&pixels, &width, &height);
    if (pixels == nullptr)
        return;

    // The dome's own radius maps to this many texels; the rest of the square is the
    // margin the drop shadow and the pointer ticks live in.
    const float perUnit = (float) size * 0.5f / KnobAtlas::kExtent;
    const float texel = 1.0f / perUnit;

    const float kb = 1.0f / (1.0f + kDomeBrighten);
    const float kd = 1.0f / (1.0f + kDomeDarken);
    const float whiteWeight = 1.0f - kb;

    for (int layer = 0; layer < layerCount; ++layer)
    {
        ImFontAtlasCustomRect* const rect = atlas.GetCustomRectByIndex(rects[layer]);
        if (rect == nullptr || !rect->IsPacked())
            continue;

        atlas.CalcCustomRectUV(rect, &uv[layer][0], &uv[layer][1]);

        for (int py = 0; py < size; ++py)
        {
            unsigned int* row = (unsigned int*) pixels
                + (std::size_t) (rect->Y + py) * (std::size_t) width + (std::size_t) rect->X;

            for (int px = 0; px < size; ++px)
            {
                const float x = ((float) px + 0.5f - (float) size * 0.5f) / perUnit;
                const float y = ((float) py + 0.5f - (float) size * 0.5f) / perUnit;
                const float d = std::sqrt(x * x + y * y);
                const float inBody = coverage(d, 1.0f, texel);
                ImU32 out = 0;

                if (layer == body)
                {
                    // Everything that is not the dome itself is black, and black
                    // survives being multiplied by the knob's colour: the drop shadow
                    // and the rim can share the layer that carries the tint.
                    const float shadowY = y - 0.25f;
                    const float shadow = coverage(std::sqrt(x * x + shadowY * shadowY),
                                                  kDomeShadowRadius, texel)
                                       * 0.157f;
                    float alpha = shadow;
                    float shade = 0.0f;

                    if (inBody > 0.0f)
                    {
                        const float t = domeParameter(x, y);
                        const float m = kd + t * (kb - kd);
                        shade = m / std::max(0.05f, 1.0f - t * whiteWeight);
                        // The dark rim the vector dome strokes at the dome's edge.
                        const float rim = clamp01((d - (1.0f - 0.045f)) / 0.045f);
                        shade = shade * (1.0f - rim) + 0.045f * rim;
                        alpha = inBody + shadow * (1.0f - inBody);
                    }

                    const int level = (int) (clamp01(shade) * 255.0f + 0.5f);
                    out = IM_COL32(level, level, level, (int) (clamp01(alpha) * 255.0f + 0.5f));
                }
                else if (layer == sheen)
                {
                    float alpha = 0.0f;
                    if (inBody > 0.0f)
                    {
                        alpha = domeParameter(x, y) * whiteWeight;
                        // The specular smear across the top of the dome.
                        const float ex = x / 0.70f;
                        const float ey = (y + 0.60f) / 0.27f;
                        if (ex * ex + ey * ey <= 1.0f)
                            alpha = 1.0f - (1.0f - alpha) * (1.0f - 36.0f / 255.0f);
                        alpha *= inBody;
                    }
                    out = IM_COL32(255, 255, 255, (int) (clamp01(alpha) * 255.0f + 0.5f));
                }
                else
                {
                    float alpha = 0.0f;
                    for (int i = 0; i < 11; ++i)
                    {
                        const float angle = kRotaryStart
                                          + (kRotaryEnd - kRotaryStart) * ((float) i / 10.0f);
                        const float dx = x - std::sin(angle) * kDomeTickRadius;
                        const float dy = y + std::cos(angle) * kDomeTickRadius;
                        alpha = std::max(alpha,
                                         coverage(std::sqrt(dx * dx + dy * dy), 0.085f, texel));
                    }
                    out = IM_COL32(255, 255, 255, (int) (clamp01(alpha) * 255.0f + 0.5f));
                }

                row[px] = out;
            }
        }
    }

    source = &atlas;
}

bool KnobAtlas::ready() const noexcept
{
    return source != nullptr && source->TexID != 0;
}

ImTextureID KnobAtlas::textureId() const noexcept
{
    return source != nullptr ? source->TexID : (ImTextureID) 0;
}

// --------------------------------------------------------------------------------------------------------------------

bool shortcutsAvailable(const Context& ctx)
{
    return !ctx.textFieldOpen
        && !ImGui::IsAnyItemActive()
        && !ImGui::GetIO().WantTextInput
        && ImGui::GetTopMostPopupModal() == nullptr;
}

// A text position on the nearest whole pixel, a half rounding up wherever it lies: the same
// under a shift by whole pixels, so text a GeometryStamp records at a fraction of a pixel
// lands where drawing it directly would.
static float onPixel(const float v)
{
    return std::floor(v + 0.5f);
}

void text(const Context& ctx, ImFont* const font, const float size, const ImVec2 at,
          const float width, const ImU32 colour, const char* const str, const Align align)
{
    if (font == nullptr || str == nullptr || *str == 0 || ctx.dl == nullptr)
        return;

    const ImVec2 extent = font->CalcTextSizeA(size, FLT_MAX, 0.0f, str);
    float x = at.x;
    if (align == Align::centre)
        x = at.x + (width - extent.x) * 0.5f;
    else if (align == Align::right)
        x = at.x + width - extent.x;

    ctx.dl->AddText(font, size, ImVec2(onPixel(x), onPixel(at.y)), colour, str);
}

void panel(const Context& ctx, const ImVec2 tl, const ImVec2 br, const ImU32 fill,
           const ImU32 border, const float borderAlpha, const float rounding,
           const float thickness)
{
    ctx.dl->AddRectFilled(tl, br, fill, rounding);
    ctx.dl->AddRect(tl, br, withAlpha(border, borderAlpha), rounding, 0, thickness);
}

static void drawVectorDome(const Context& ctx, const ImVec2 centre, const float bodyRadius,
                           const ImU32 fill)
{
    const Theme& theme = *ctx.theme;

    for (int i = 0; i < 11; ++i)
    {
        const float t = kRotaryStart + (kRotaryEnd - kRotaryStart) * ((float) i / 10.0f);
        const float radius = bodyRadius * kDomeTickRadius;
        const ImVec2 p(centre.x + std::sin(t) * radius, centre.y - std::cos(t) * radius);
        ctx.dl->AddCircleFilled(p, std::max(0.9f, bodyRadius * 0.064f), theme.knobTick, 8);
    }

    ctx.dl->AddCircleFilled(ImVec2(centre.x, centre.y + bodyRadius * 0.25f),
                            bodyRadius * kDomeShadowRadius, IM_COL32(0, 0, 0, 40), 24);

    const ImU32 hi = brighter(fill, kDomeBrighten);
    const ImU32 lo = darker(fill, kDomeDarken);
    const ImVec2 highlight(centre.x + bodyRadius * kDomeHighlightX,
                           centre.y + bodyRadius * kDomeHighlightY);

    constexpr int kSteps = 12;
    for (int i = 0; i < kSteps; ++i)
    {
        const float t = (float) i / (float) (kSteps - 1);
        const float ringRadius = bodyRadius * (1.0f - t * 0.92f);
        const ImVec2 c(centre.x + (highlight.x - centre.x) * t,
                       centre.y + (highlight.y - centre.y) * t);
        ctx.dl->AddCircleFilled(c, ringRadius, lerpColour(lo, hi, t), 32);
    }

    ctx.dl->AddEllipseFilled(ImVec2(centre.x, centre.y - bodyRadius * 0.60f),
                             ImVec2(bodyRadius * 0.70f, bodyRadius * 0.27f),
                             IM_COL32(255, 255, 255, 0x24), 0.0f, 20);
    ctx.dl->AddCircle(centre, bodyRadius, IM_COL32(0x0b, 0x0b, 0x0d, 255), 32, 1.0f);
}

// --------------------------------------------------------------------------------------------------------------------
// GeometryStamp

std::uint64_t GeometryStamp::keyOf(const std::initializer_list<float> values) noexcept
{
    std::uint64_t hash = 1469598103934665603ull;
    for (const float value : values)
    {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        hash = (hash ^ bits) * 1099511628211ull;
    }
    return hash;
}

std::uint64_t GeometryStamp::withAtlas(const Context& ctx, const std::uint64_t key, const ImVec2 phase) noexcept
{
    const ImDrawListSharedData* const shared = ctx.dl != nullptr ? ctx.dl->_Data : nullptr;
    const ImVec2 white = shared != nullptr ? shared->TexUvWhitePixel : ImVec2();
    std::uint64_t texture = 0;
    if (ctx.dl != nullptr)
    {
        const ImTextureID id = ctx.dl->_CmdHeader.TextureId;
        std::memcpy(&texture, &id, std::min(sizeof(texture), sizeof(id)));
    }
    return (key ^ texture * 1099511628211ull) ^ keyOf({ white.x, white.y, phase.x, phase.y });
}

bool GeometryStamp::holds(const Context& ctx, const ImVec2 origin, const std::uint64_t key) const noexcept
{
    const ImVec2 phase(origin.x - std::floor(origin.x), origin.y - std::floor(origin.y));
    return recorded && recordedKey == withAtlas(ctx, key, phase);
}

ImDrawList* GeometryStamp::begin(Context& ctx)
{
    ImDrawList* const target = ctx.dl;
    scratch.reset(new ImDrawList(target->_Data));
    scratch->_ResetForNewFrame();
    scratch->Flags = target->Flags;
    scratch->_FringeScale = target->_FringeScale;
    scratch->PushClipRect(ImVec2(-1.0e6f, -1.0e6f), ImVec2(1.0e6f, 1.0e6f));
    scratch->PushTextureID(target->_CmdHeader.TextureId);
    ctx.dl = scratch.get();
    return target;
}

void GeometryStamp::end(Context& ctx, ImDrawList* const target, const std::uint64_t key)
{
    ctx.dl = target;
    // Copied as one block of vertices, a recording has to fit one command: one that changed
    // the clip or the texture, added a callback, or ran past what 16-bit indices reach, is
    // drawn directly.
    int commands = 0;
    bool callback = false;
    for (const ImDrawCmd& command : scratch->CmdBuffer)
    {
        callback = callback || command.UserCallback != nullptr;
        if (command.ElemCount != 0)
            ++commands;
    }
    direct = callback || commands > 1 || (sizeof(ImDrawIdx) == 2 && scratch->VtxBuffer.Size >= (1 << 16));
    texture = scratch->_CmdHeader.TextureId;
    if (direct)
    {
        vertices.clear();
        indices.clear();
    }
    else
    {
        vertices = scratch->VtxBuffer;
        indices = scratch->IdxBuffer;
    }
    scratch.reset();
    recordedKey = key;
    recorded = true;
}

void GeometryStamp::replay(ImDrawList& dl, const ImVec2 origin) const
{
    if (indices.Size == 0 || vertices.Size == 0)
        return;
    const bool otherTexture = dl._CmdHeader.TextureId != texture;
    if (otherTexture)
        dl.PushTextureID(texture);
    dl.PrimReserve(indices.Size, vertices.Size);
    const unsigned int base = dl._VtxCurrentIdx;
    ImDrawVert* vertex = dl._VtxWritePtr;
    for (const ImDrawVert& source : vertices)
    {
        *vertex = source;
        vertex->pos.x += origin.x;
        vertex->pos.y += origin.y;
        ++vertex;
    }
    ImDrawIdx* index = dl._IdxWritePtr;
    for (const ImDrawIdx source : indices)
        *index++ = static_cast<ImDrawIdx>(base + source);
    dl._VtxWritePtr = vertex;
    dl._IdxWritePtr = index;
    dl._VtxCurrentIdx += static_cast<unsigned int>(vertices.Size);
    if (otherTexture)
        dl.PopTextureID();
}

void drawKnobDome(const Context& ctx, const ImVec2 centre, const float radius,
                  const float norm, const ImU32 fill)
{
    const float well = radius - ctx.s(2.0f);
    if (well <= 1.0f)
        return;

    const Theme& theme = *ctx.theme;
    const float bodyRadius = well * kDomeBodyRatio;

    if (ctx.knobAtlas != nullptr && ctx.knobAtlas->ready())
    {
        const float extent = bodyRadius * KnobAtlas::kExtent;
        const ImVec2 tl(centre.x - extent, centre.y - extent);
        const ImVec2 br(centre.x + extent, centre.y + extent);
        const ImTextureID texture = ctx.knobAtlas->textureId();

        ctx.dl->AddImage(texture, tl, br, ctx.knobAtlas->uvMin(KnobAtlas::body),
                         ctx.knobAtlas->uvMax(KnobAtlas::body), fill);
        ctx.dl->AddImage(texture, tl, br, ctx.knobAtlas->uvMin(KnobAtlas::sheen),
                         ctx.knobAtlas->uvMax(KnobAtlas::sheen), IM_COL32_WHITE);
        ctx.dl->AddImage(texture, tl, br, ctx.knobAtlas->uvMin(KnobAtlas::ticks),
                         ctx.knobAtlas->uvMax(KnobAtlas::ticks), theme.knobTick);
    }
    else
    {
        drawVectorDome(ctx, centre, bodyRadius, fill);
    }

    const float angle = kRotaryStart + clamp01(norm) * (kRotaryEnd - kRotaryStart);
    const ImVec2 dir(std::sin(angle), -std::cos(angle));
    ctx.dl->AddLine(ImVec2(centre.x + dir.x * bodyRadius * 0.82f,
                           centre.y + dir.y * bodyRadius * 0.82f),
                    ImVec2(centre.x + dir.x * bodyRadius, centre.y + dir.y * bodyRadius),
                    theme.knobPointerShadow, std::max(2.4f, well * 0.13f));
    ctx.dl->AddLine(ImVec2(centre.x + dir.x * bodyRadius * 0.16f,
                           centre.y + dir.y * bodyRadius * 0.16f),
                    ImVec2(centre.x + dir.x * bodyRadius * 0.76f,
                           centre.y + dir.y * bodyRadius * 0.76f),
                    theme.knobPointer, std::max(2.0f, well * 0.10f));
}

// --------------------------------------------------------------------------------------------------------------------

// hitArea(), and whether the item was clicked: pressed on it and let go over it, so a
// press that began on another control and was dragged here is no click on this one.
static bool hitItem(Context& ctx, const char* const id, const ImVec2 tl, const ImVec2 br, bool& clicked)
{
    ++ctx.widgets;
    ImGui::SetCursorScreenPos(tl);
    const bool pressed = ImGui::InvisibleButton(id, ImVec2(std::max(1.0f, br.x - tl.x), std::max(1.0f, br.y - tl.y)));
    // A pointer release only: keyboard navigation presses an item too, and Space must not
    // toggle the switch that was clicked last.
    clicked = pressed && ImGui::IsMouseReleased(ImGuiMouseButton_Left);
    return ImGui::IsItemHovered();
}

// Settings a caller made for the next item, such as SetNextItemShortcut() or
// SetNextItemAllowOverlap(): only a full item takes them, so a knob or a readout with some
// pending is one even out of the pointer's reach.
static bool nextItemPending()
{
    const ImGuiNextItemData& next = GImGui->NextItemData;
    return next.HasFlags != ImGuiNextItemDataFlags_None || next.ItemFlags != ImGuiItemFlags_None;
}

// A knob or a readout the pointer cannot reach this frame takes its place in the layout and
// becomes the last item, under its own id and rectangle, without the hover and press
// bookkeeping an item costs: a caller's IsItemHovered() or GetItemRectMin() after it reads
// it, not the item before.
static void placeUnreached(const ImGuiID id, const ImVec2 tl, const ImVec2 br)
{
    const ImRect bb(tl, ImVec2(std::max(tl.x + 1.0f, br.x), std::max(tl.y + 1.0f, br.y)));
    ImGui::SetCursorScreenPos(tl);
    ImGui::ItemSize(bb.GetSize());
    const ImGuiItemStatusFlags status = ImGui::IsClippedEx(bb, id) ? ImGuiItemStatusFlags_None
                                                                   : ImGuiItemStatusFlags_Visible;
    ImGui::SetLastItemData(id, GImGui->CurrentItemFlags, status, bb);
}

bool hitArea(Context& ctx, const char* const id, const ImVec2 tl, const ImVec2 br)
{
    bool clicked = false;
    return hitItem(ctx, id, tl, br, clicked);
}

// A right button let go over the item just submitted, after the latest right press landed on
// it. The right button does not activate an item, so the window's storage keeps the item a
// right press landed on, with the time of that press: a control drawn in its place, or a
// press that landed on nothing, does not take another control's press.
static bool rightClickedOn(const bool hovered)
{
    static const ImGuiID kItemKey = ImHashStr("dusk.rightPress.item");
    static const ImGuiID kTimeKey = ImHashStr("dusk.rightPress.time");
    ImGuiStorage* const storage = ImGui::GetStateStorage();
    const ImGuiID id = ImGui::GetItemID();
    const float pressedAt = (float) ImGui::GetIO().MouseClickedTime[ImGuiMouseButton_Right];
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
    {
        storage->SetInt(kItemKey, (int) id);
        storage->SetFloat(kTimeKey, pressedAt);
    }
    return hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && (ImGuiID) storage->GetInt(kItemKey, 0) == id
        && !differs(storage->GetFloat(kTimeKey, -1.0f), pressedAt);
}

// Without a DragState there is no gesture to say a press was a reset, so the window's storage
// keeps that under the item's id until the item lets go, and the rest of a reset press leaves
// the value at its default.
static bool resetHeldWithoutDrag(const bool resetNow)
{
    ImGuiStorage* const storage = ImGui::GetStateStorage();
    const ImGuiID id = ImGui::GetItemID();
    if (resetNow)
        storage->SetBool(id, true);
    else if (storage->GetBool(id, false) && (ImGui::IsItemActivated() || !ImGui::IsItemActive()))
        storage->SetBool(id, false);
    return storage->GetBool(id, false);
}

void valueBubble(const Context& ctx, const ImVec2 anchor, const char* const str)
{
    if (str == nullptr || *str == 0)
        return;

    const Theme& theme = *ctx.theme;
    ImFont* const font = ctx.fonts->value != nullptr ? ctx.fonts->value : ImGui::GetFont();
    const float size = ctx.s(11.0f);
    const ImVec2 extent = font->CalcTextSizeA(size, FLT_MAX, 0.0f, str);
    const float padX = ctx.s(5.0f);
    const float padY = ctx.s(3.0f);

    const ImVec2 tl(anchor.x + ctx.s(12.0f), anchor.y - extent.y * 0.5f - padY);
    const ImVec2 br(tl.x + extent.x + padX * 2.0f, tl.y + extent.y + padY * 2.0f);

    // The foreground list, so a strip drawn later cannot cover the readout.
    ImDrawList* const dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled(tl, br, theme.bubbleFill, ctx.s(3.0f));
    dl->AddRect(tl, br, theme.bubbleBorder, ctx.s(3.0f), 0, ctx.s(0.8f));
    dl->AddText(font, size, ImVec2(onPixel(tl.x + padX), onPixel(tl.y + padY)),
                theme.bubbleText, str);
}

void drawDragBubble(Context& ctx)
{
    if (ctx.drag == nullptr)
        return;
    // A control that stops being drawn while it is held never sees its release; Dear ImGui
    // drops it as the active item a frame later, and the gesture ends with it.
    if (ctx.drag->active != 0 && ImGui::GetActiveID() != ctx.drag->active)
        ctx.drag->active = 0;
    if (ctx.drag->bubbleText[0] != 0)
        valueBubble(ctx, ctx.drag->bubbleAt, ctx.drag->bubbleText);
    ctx.drag->bubbleText[0] = 0;
}

// Shift, or Ctrl or Cmd. ImGui reports Cmd as Ctrl where it swaps the two for macOS and
// as Super where it does not, so both count.
static bool fineDragHeld(const ImGuiIO& io) noexcept
{
    return io.KeyShift || io.KeyCtrl || io.KeySuper;
}

// Alt and nothing else, the click a JUCE slider resets on.
static bool resetClickHeld(const ImGuiIO& io) noexcept
{
    return io.KeyAlt && !io.KeyShift && !io.KeyCtrl && !io.KeySuper;
}

// Starts the gesture of the item just submitted when it was pressed this frame, and
// says whether the press was a reset. A reset owns the rest of its gesture, as in a
// JUCE slider, so a double-click held and moved does not drag the value back. Without
// a DragState there is no gesture to start, but the press can still be a reset.
static bool beginGesture(DragState* const drag, const float value, const Range& range)
{
    // A pointer press only: keyboard navigation activates an item too, and a key held
    // down must not turn the pointer's movement into a drag.
    const ImGuiIO& io = ImGui::GetIO();
    if (!ImGui::IsItemActivated() || !io.MouseDown[ImGuiMouseButton_Left])
        return false;

    const bool reset = resetClickHeld(io) || ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
    if (drag != nullptr)
    {
        drag->active = ImGui::GetItemID();
        drag->startValue = value;
        drag->travel = range.toNorm(value);
        drag->moved = false;
        drag->relative = false;
        drag->resetOnly = reset;
    }
    return reset;
}

// True while the item just submitted is being dragged by a gesture that is not a reset.
// Clears the gesture once the item lets go.
static bool continueGesture(DragState* const drag)
{
    if (drag == nullptr || drag->active != ImGui::GetItemID())
        return false;

    if (!ImGui::IsItemActive() || !ImGui::GetIO().MouseDown[ImGuiMouseButton_Left])
    {
        drag->active = 0;
        return false;
    }
    return !drag->resetOnly;
}

KnobResult knob(Context& ctx, const char* const id, const ImVec2 centre, const float radius,
                const float value, const Range& range, const float defaultValue,
                const KnobStyle& style)
{
    const Theme& theme = *ctx.theme;
    const ImGuiIO& io = ImGui::GetIO();
    DragState* const drag = ctx.drag;
    KnobResult result;
    result.value = value;

    const ImVec2 tl(centre.x - radius, centre.y - radius);
    const ImVec2 br(centre.x + radius, centre.y + radius);
    // A knob the pointer is not over, that no press or drag holds, cannot be turned this
    // frame: it draws without asking Dear ImGui to track it, which a view with hundreds
    // of knobs would otherwise pay for on every frame.
    const ImGuiID itemId = ImGui::GetID(id);
    if (ImGui::IsMouseHoveringRect(tl, br, false) || ImGui::GetActiveID() == itemId
        || (drag != nullptr && drag->active == itemId) || nextItemPending())
    {
        result.hovered = hitArea(ctx, id, tl, br);
        result.rightClicked = rightClickedOn(result.hovered);

        const bool reset = beginGesture(drag, value, range);
        // A reset owns the rest of its press, the wheel included.
        const bool resetHeld = drag != nullptr ? drag->active == ImGui::GetItemID() && drag->resetOnly
                                               : resetHeldWithoutDrag(reset);
        if (reset)
        {
            result.value = defaultValue;
            result.reset = true;
        }
        else if (continueGesture(drag))
        {
            // The press frame's delta is the pointer arriving, not the drag.
            if (!ImGui::IsItemActivated() && differs(io.MouseDelta.y, 0.0f))
            {
                const float fine = fineDragHeld(io) ? 0.25f : 1.0f;
                drag->travel -= io.MouseDelta.y / ctx.s(style.dragTravel) * fine;
                drag->moved = true;
            }
            // Until the pointer moves, a press leaves the value alone: snapping it, or the
            // round trip through the travel law, would change it with nothing turned.
            if (drag->moved)
                result.value = range.snap(range.fromNorm(drag->travel));
            result.dragging = true;
        }

        if (result.hovered && !resetHeld && differs(io.MouseWheel, 0.0f))
        {
            // At least one interval per whole notch, as a JUCE slider moves, or a notch smaller
            // than a step would snap back to where it started and a stepped knob would not turn.
            // A high-resolution wheel sends fractions of a notch: they add up until they are worth
            // an interval or make a whole notch. On macOS a fraction can be a whole notch of a
            // wheel that turns slowly, and in a browser that is up to its idea of a line, so
            // there each one counts on its own.
           #if defined(__APPLE__) || defined(__EMSCRIPTEN__)
            const float wheel = io.MouseWheel;
           #else
            ImGuiStorage* const storage = ImGui::GetStateStorage();
            const ImGuiID wheelRest = ImHashStr("dusk.knob.wheelRest", 0, itemId);
            const float rest = storage->GetFloat(wheelRest, 0.0f);
            const float wheel = io.MouseWheel + (rest * io.MouseWheel > 0.0f ? rest : 0.0f);
           #endif
            const float target = range.fromNorm(range.toNorm(result.value) + wheel * style.wheelStep);
            const float delta = target - result.value;
            const float travel = std::fabs(delta);
            const float notches = std::floor(std::fabs(wheel) + 0.001f);
            float distance = std::max(range.interval * std::max(1.0f, notches), travel);
           #if defined(__APPLE__) || defined(__EMSCRIPTEN__)
            const bool collecting = false;
           #else
            const float turned = std::fabs(wheel);
            const bool collecting = turned < 0.999f && travel < range.interval;
            float left = collecting ? turned : 0.0f;
            if (!collecting && range.interval > 0.0f && turned - notches > 0.001f)
            {
                // With a part of a notch the knob only moves by the steps that are complete, and what is
                // left counts towards the next one. A step takes a notch, or less if a notch travels further.
                const bool stepPerNotch = travel < range.interval * turned;
                const float steps = stepPerNotch ? notches : std::floor(travel / range.interval + 0.001f);
                distance = range.interval * steps;
                // The travel from there to the target, which the law of the range can spread unevenly.
                const float moved = result.value + (delta < 0.0f ? -distance : distance);
                left = stepPerNotch ? turned - steps
                                    : std::fabs((range.toNorm(target) - range.toNorm(moved)) / style.wheelStep);
            }
            storage->SetFloat(wheelRest, std::copysign(left, wheel));
           #endif
            if (!collecting && differs(delta, 0.0f))
            {
                result.value = range.snap(result.value + (delta < 0.0f ? -distance : distance));
                // A notch while the knob is held moves the drag with it, or the next frame of
                // the drag would put the value back.
                if (result.dragging)
                    drag->travel = range.toNorm(result.value);
            }
        }

    }
    else
    {
        ++ctx.widgets;
        placeUnreached(itemId, tl, br);
    }

    result.changed = differs(result.value, value);

    drawKnobDome(ctx, centre, radius, range.toNorm(result.value),
                 style.fill != 0 ? style.fill : theme.knobFill);

    if (style.outline != 0)
        ctx.dl->AddCircle(centre, radius - ctx.s(1.0f), style.outline, 32, ctx.s(1.4f));

    if (style.caption != nullptr)
        text(ctx, ctx.fonts->label, ctx.s(9.0f),
             ImVec2(centre.x - ctx.s(24.0f), centre.y - radius - ctx.s(11.0f)), ctx.s(48.0f),
             theme.textDim, style.caption);

    if (style.value != nullptr)
    {
        text(ctx, ctx.fonts->label, ctx.s(10.5f),
             ImVec2(centre.x - ctx.s(28.0f), centre.y + radius + ctx.s(1.0f)), ctx.s(56.0f),
             theme.textValue, style.value);

        if (result.dragging && style.bubble && ctx.drag != nullptr)
        {
            std::snprintf(ctx.drag->bubbleText, sizeof(ctx.drag->bubbleText), "%s", style.value);
            ctx.drag->bubbleAt = ImVec2(br.x, centre.y);
        }
    }

    return result;
}

// --------------------------------------------------------------------------------------------------------------------

ButtonResult textButton(Context& ctx, const char* const id, const ImVec2 tl, const ImVec2 br,
                        const char* const label, const bool on, const ButtonStyle& style)
{
    const Theme& theme = *ctx.theme;
    ButtonResult result;
    result.hovered = hitItem(ctx, id, tl, br, result.clicked);
    result.rightClicked = rightClickedOn(result.hovered);

    const ImU32 offFill = style.offFill != 0 ? style.offFill : theme.buttonOff;
    const ImU32 onFill = style.onFill != 0 ? style.onFill : theme.textBright;
    const float rounding = ctx.s(style.rounding);

    ctx.dl->AddRectFilled(tl, br, on ? onFill : offFill, rounding);
    if (result.hovered)
        ctx.dl->AddRectFilled(tl, br,
                              IM_COL32(255, 255, 255, ImGui::IsItemActive() ? 30 : 16), rounding);
    if (style.border)
        ctx.dl->AddRect(tl, br, withAlpha(theme.knobOutline, 0.55f), rounding, 0, ctx.s(0.8f));

    const float size = ctx.s(style.fontSize);
    text(ctx, style.font != nullptr ? style.font : ctx.fonts->pill, size,
         ImVec2(tl.x, tl.y + (br.y - tl.y - size) * 0.5f - ctx.s(1.0f)), br.x - tl.x,
         on ? (style.onText != 0 ? style.onText : theme.textOn)
            : (style.offText != 0 ? style.offText : theme.textDim),
         label);

    return result;
}

ButtonResult togglePlate(Context& ctx, const char* const id, const ImVec2 tl, const ImVec2 br,
                         const char* const label, const bool on, const TogglePlateStyle& style)
{
    const Theme& theme = *ctx.theme;
    ImDrawList* const dl = ctx.dl;
    ButtonResult result;

    // Too small to draw is too small to click: nothing invisible toggles a setting.
    const float px = ctx.s(1.0f);
    if (br.x - tl.x < px * 6.0f || br.y - tl.y < px * 6.0f)
        return result;

    result.hovered = hitItem(ctx, id, tl, br, result.clicked);
    result.rightClicked = rightClickedOn(result.hovered);

    const ImU32 cap = on ? (style.lit != 0 ? style.lit : theme.lampOn)
                         : (style.face != 0 ? style.face : theme.plateFace);
    const float r = ctx.s(style.rounding);
    const auto inset = [&](const float left, const float top, const float right, const float bottom,
                           const ImU32 colour, const float rounding) {
        dl->AddRectFilled(ImVec2(tl.x + left, tl.y + top), ImVec2(br.x - right, br.y - bottom), colour,
                          std::max(0.0f, rounding));
    };

    // Nested fills rather than bevel lines, so the edges stay one pixel wide and square
    // at any scale. Raised: lit along the top and left, the cap's side dark along the
    // right and deep along the bottom. Recessed: the bezel's shadow across the top and
    // left, and the lit cap catching light along the bottom and right.
    inset(0.0f, 0.0f, 0.0f, 0.0f, theme.ledRing, r);
    if (on)
    {
        inset(px, px, px, px, darker(cap, 1.1f), r - px);
        inset(px * 2.0f, px * 2.0f, px, px, brighter(cap, 0.5f), r - px * 2.0f);
        inset(px * 2.0f, px * 3.0f, px * 2.0f, px * 2.0f, cap, r - px * 2.0f);
    }
    else
    {
        inset(px, px, px, px, brighter(cap, 1.0f), r - px);
        inset(px * 2.0f, px * 2.0f, px, px, darker(cap, 0.73f), r - px * 2.0f);
        inset(px * 2.0f, px * 2.0f, px * 2.0f, px * 4.0f, cap, r - px * 2.0f);
    }

    if (result.hovered)
        dl->AddRectFilled(ImVec2(tl.x + px * 2.0f, tl.y + px * 2.0f), ImVec2(br.x - px * 2.0f, br.y - px * 2.0f),
                          IM_COL32(255, 255, 255, ImGui::IsItemActive() ? 30 : 16), std::max(0.0f, r - px * 2.0f));

    // The legend rides with the cap: up a pixel raised, down a pixel pressed in.
    const float size = ctx.s(style.fontSize);
    const float faceTop = tl.y + px * 2.0f;
    const float faceBottom = br.y - px * (on ? 2.0f : 4.0f);
    text(ctx, style.font != nullptr ? style.font : ctx.fonts->pill, size,
         ImVec2(tl.x + px * 2.0f, (faceTop + faceBottom - size) * 0.5f + (on ? px : 0.0f)),
         br.x - tl.x - px * 4.0f,
         on ? (style.onText != 0 ? style.onText : theme.textOn)
            : (style.offText != 0 ? style.offText : theme.textValue),
         label);

    return result;
}

ButtonBankResult buttonBank(Context& ctx, const char* const id, const ImVec2 tl, const ImVec2 br,
                            const char* const* const labels, const int count, const int selected,
                            const ButtonBankStyle& style)
{
    ButtonBankResult result;

    if (labels == nullptr || count <= 0)
        return result;

    const Theme& theme = *ctx.theme;
    ImDrawList* const dl = ctx.dl;

    const ImU32 face = style.face != 0 ? style.face : theme.buttonOff;
    const ImU32 faceActive = style.faceActive != 0 ? style.faceActive : darker(face, 0.35f);
    const ImU32 border = style.border != 0 ? style.border : theme.pillBorder;
    const ImU32 tabColour = style.tab != 0 ? style.tab : theme.grHandle;
    const ImU32 labelColour = style.label != 0 ? style.label : theme.textDim;
    const ImU32 labelActive = style.labelActive != 0 ? style.labelActive : theme.textBright;
    const ImU32 captionColour = style.caption != 0 ? style.caption : theme.textDim;

    ImFont* const font = style.font != nullptr ? style.font
                       : (ctx.fonts != nullptr && ctx.fonts->caption != nullptr ? ctx.fonts->caption
                                                                               : ImGui::GetFont());
    const float fontSize = ctx.s(style.fontSize);
    const bool vertical = style.orientation == BankOrientation::vertical;

    // The label gutter comes off the cross axis before the buttons are divided up, so a
    // bank keeps the box it was given whichever way its labels are placed.
    const float gutter = style.labelSide == BankLabelSide::inside ? 0.0f : ctx.s(style.labelGutter);
    ImVec2 bankTl = tl;
    ImVec2 bankBr = br;

    if (style.labelSide == BankLabelSide::before)
    {
        if (vertical)
            bankTl.x += gutter;
        else
            bankTl.y += gutter;
    }
    else if (style.labelSide == BankLabelSide::after)
    {
        if (vertical)
            bankBr.x -= gutter;
        else
            bankBr.y -= gutter;
    }

    if (bankBr.x - bankTl.x < 2.0f || bankBr.y - bankTl.y < 2.0f)
        return result;

    if (style.captionText != nullptr)
    {
        const float size = ctx.s(style.captionSize);
        text(ctx, font, size, ImVec2(tl.x, tl.y - size - ctx.s(4.0f)), br.x - tl.x, captionColour,
             style.captionText);
    }

    const float gap = ctx.s(style.gap);
    const float axis = vertical ? bankBr.y - bankTl.y : bankBr.x - bankTl.x;
    const float pitch = (axis + gap) / (float) count;
    const float length = std::max(ctx.s(2.0f), pitch - gap);
    const float rounding = ctx.s(style.rounding);

    for (int position = 0; position < count; ++position)
    {
        const int index = style.order != nullptr ? style.order[position] : position;
        if (index < 0 || index >= count)
            continue;

        const float offset = (float) position * pitch;
        const ImVec2 buttonTl = vertical ? ImVec2(bankTl.x, bankTl.y + offset)
                                         : ImVec2(bankTl.x + offset, bankTl.y);
        const ImVec2 buttonBr = vertical ? ImVec2(bankBr.x, buttonTl.y + length)
                                         : ImVec2(buttonTl.x + length, bankBr.y);

        // The id stack rather than a composed string, so a long caller id cannot truncate
        // two buttons down to the same ImGui id.
        ImGui::PushID(index);
        bool clicked = false;
        const bool hovered = hitItem(ctx, id != nullptr ? id : "##bank", buttonTl, buttonBr, clicked);
        const bool held = hovered && ImGui::IsItemActive();
        ImGui::PopID();

        const bool active = index == selected;

        if (hovered)
            result.hovered = index;
        if (clicked)
        {
            result.clicked = index;
            result.changed = !active;
        }

        const bool down = active && style.activeStyle == BankActiveStyle::pressed;

        if (style.shadow && !down)
            dl->AddRectFilled(ImVec2(buttonTl.x + ctx.s(2.0f), buttonTl.y + ctx.s(3.0f)),
                              ImVec2(buttonBr.x + ctx.s(2.0f), buttonBr.y + ctx.s(3.0f)),
                              IM_COL32(0, 0, 0, 130), rounding);

        ImU32 fill = active ? faceActive : face;
        if (hovered)
            fill = brighter(fill, held ? 0.35f : 0.18f);
        dl->AddRectFilled(buttonTl, buttonBr, fill, rounding);

        // The bevel is what carries "pressed": lit along the top and left when the button
        // stands proud, and along the bottom and right when it is pushed in.
        const ImU32 lit = withAlpha(brighter(fill, 0.55f), 0.75f);
        const ImU32 shade = withAlpha(darker(fill, 0.6f), 0.75f);
        const float bevel = ctx.s(1.0f);
        dl->AddLine(ImVec2(buttonTl.x + bevel, buttonTl.y + bevel),
                    ImVec2(buttonBr.x - bevel, buttonTl.y + bevel), down ? shade : lit, bevel);
        dl->AddLine(ImVec2(buttonTl.x + bevel, buttonTl.y + bevel),
                    ImVec2(buttonTl.x + bevel, buttonBr.y - bevel), down ? shade : lit, bevel);
        dl->AddLine(ImVec2(buttonTl.x + bevel, buttonBr.y - bevel),
                    ImVec2(buttonBr.x - bevel, buttonBr.y - bevel), down ? lit : shade, bevel);
        dl->AddLine(ImVec2(buttonBr.x - bevel, buttonTl.y + bevel),
                    ImVec2(buttonBr.x - bevel, buttonBr.y - bevel), down ? lit : shade, bevel);

        dl->AddRect(buttonTl, buttonBr, border, rounding, 0, ctx.s(0.9f));

        if (active && style.activeStyle == BankActiveStyle::tab)
        {
            // A strip along the leading edge: the left of a column, the top of a row.
            const float thickness = ctx.s(2.5f);
            const ImVec2 stripTl(buttonTl.x + bevel, buttonTl.y + bevel);
            const ImVec2 stripBr = vertical ? ImVec2(stripTl.x + thickness, buttonBr.y - bevel)
                                            : ImVec2(buttonBr.x - bevel, stripTl.y + thickness);
            dl->AddRectFilled(stripTl, stripBr, tabColour);
        }

        const ImU32 ink = active ? labelActive : labelColour;
        const char* const label = labels[index];

        switch (style.labelSide)
        {
        case BankLabelSide::inside:
            text(ctx, font, fontSize,
                 ImVec2(buttonTl.x, buttonTl.y + (buttonBr.y - buttonTl.y - fontSize) * 0.5f),
                 buttonBr.x - buttonTl.x, ink, label);
            break;

        case BankLabelSide::before:
            if (vertical)
                text(ctx, font, fontSize,
                     ImVec2(tl.x, buttonTl.y + (buttonBr.y - buttonTl.y - fontSize) * 0.5f),
                     gutter - ctx.s(style.labelGap), ink, label, Align::right);
            else
                text(ctx, font, fontSize,
                     ImVec2(buttonTl.x, bankTl.y - gutter + ctx.s(style.labelGap)),
                     buttonBr.x - buttonTl.x, ink, label);
            break;

        case BankLabelSide::after:
            if (vertical)
                text(ctx, font, fontSize,
                     ImVec2(bankBr.x + ctx.s(style.labelGap),
                            buttonTl.y + (buttonBr.y - buttonTl.y - fontSize) * 0.5f),
                     gutter - ctx.s(style.labelGap), ink, label, Align::left);
            else
                text(ctx, font, fontSize,
                     ImVec2(buttonTl.x, bankBr.y + ctx.s(style.labelGap)),
                     buttonBr.x - buttonTl.x, ink, label);
            break;
        }
    }

    return result;
}

PillResult modulePill(Context& ctx, const char* const id, const ImVec2 tl, const ImVec2 br,
                      const char* const label, const bool engaged, const ImU32 accent,
                      const PillStyle& style)
{
    const Theme& theme = *ctx.theme;
    const float width = br.x - tl.x;
    const float height = br.y - tl.y;
    const float dividerX = tl.x + width * 0.20f;
    const bool below = style.meter == PillMeter::below;

    PillResult result;
    bool clicked = false;
    result.hovered = hitItem(ctx, id, tl, br, clicked);
    result.labelAt = ImVec2(dividerX, br.y);
    result.meterTl = result.meterBr = tl;

    // A half's click is pressed and let go on that half. The half the press landed on is
    // kept with the item, so a pill that changes size while it is held still knows it.
    const ImGuiIO& io = ImGui::GetIO();
    const bool onLed = io.MousePos.x < dividerX;
    ImGuiStorage* const storage = ImGui::GetStateStorage();
    const ImGuiID pressedOnLed = ImHashStr("dusk.pill.pressedOnLed", 0, ImGui::GetItemID());
    if (ImGui::IsItemActivated())
        storage->SetBool(pressedOnLed, onLed);
    if (clicked && onLed == storage->GetBool(pressedOnLed, onLed))
    {
        if (onLed)
            result.toggled = true;
        else
            result.labelClicked = true;
    }
    result.rightClicked = rightClickedOn(result.hovered);

    if (style.framed)
    {
        ctx.dl->AddRectFilled(tl, br, withAlpha(theme.pillFill, 0.92f), ctx.s(4.0f));
        ctx.dl->AddRect(tl, br, theme.pillBorder, ctx.s(4.0f), 0, ctx.s(0.9f));
    }
    if (result.hovered)
        ctx.dl->AddRectFilled(tl, br, IM_COL32(255, 255, 255, ImGui::IsItemActive() ? 46 : 23),
                              ctx.s(4.0f));

    // With the meter below, the LED and the label share a header row and the meter
    // takes the rest; the halves still split the whole pill for clicks.
    const float rowHeight = below ? std::min(height, ctx.s(style.headerHeight)) : height;

    if (style.framed)
        ctx.dl->AddLine(ImVec2(dividerX, tl.y + ctx.s(2.0f)),
                        ImVec2(dividerX, (below ? tl.y + rowHeight : br.y) - ctx.s(2.0f)),
                        withAlpha(theme.pillDivider, 0.55f), ctx.s(1.0f));

    float ledRadius = std::min(std::max(std::min(width - ctx.s(8.0f), rowHeight - ctx.s(6.0f)),
                                        ctx.s(5.0f)),
                               ctx.s(9.0f))
                    * 0.5f;
    if (below)
        ledRadius = std::min(ledRadius, std::max(0.5f, (dividerX - tl.x - ctx.s(2.0f)) * 0.5f));
    const ImVec2 ledCentre(tl.x + width * 0.10f, tl.y + rowHeight * 0.5f);
    const ImU32 lamp = accent != 0 ? accent : theme.lampOn;
    ctx.dl->AddCircleFilled(ledCentre, ledRadius + ctx.s(1.0f), theme.ledRing, 16);
    ctx.dl->AddCircleFilled(ledCentre, ledRadius, engaged ? lamp : theme.ledOff, 16);
    if (engaged)
        ctx.dl->AddCircleFilled(ImVec2(ledCentre.x, ledCentre.y - ledRadius * 0.3f),
                                ledRadius * 0.45f, withAlpha(brighter(lamp, 0.8f), 0.55f), 12);

    float labelRight = br.x;

    if (style.meter == PillMeter::right)
    {
        const float meterWidth = style.meterWidth > 0.0f
                               ? ctx.s(style.meterWidth)
                               : std::min(std::max(width * 0.295f, ctx.s(25.0f)), ctx.s(47.0f));
        const float right = br.x - ctx.s(3.0f);
        const float left = std::max(dividerX + ctx.s(1.0f), right - meterWidth);
        result.meterTl = ImVec2(left, tl.y + ctx.s(2.0f));
        result.meterBr = ImVec2(right, br.y - ctx.s(2.0f));
        labelRight = std::max(dividerX, left - ctx.s(3.0f));
    }
    else if (below)
    {
        result.meterTl = ImVec2(tl.x + ctx.s(1.25f), tl.y + rowHeight + ctx.s(0.35f));
        result.meterBr = ImVec2(br.x - ctx.s(1.25f), std::max(result.meterTl.y, br.y - ctx.s(0.35f)));
    }

    const ImU32 offText = style.offText != 0 ? style.offText
                        : (style.framed ? theme.textBypassed : theme.pillTextBare);
    const ImU32 onText = style.onText != 0 ? style.onText : theme.textBright;

    // A narrow stacked pill sets its label smaller, as the JUCE pill does under 40 px. A
    // label wider than its room is set smaller to fit and clipped at the meter slot, and one
    // with no room is left out.
    ImFont* const font = style.font != nullptr ? style.font : ctx.fonts->pill;
    float size = ctx.s(below && width < ctx.s(40.0f) ? 8.0f : 10.5f);
    const float room = labelRight - dividerX;
    if (font != nullptr && label != nullptr && *label != 0 && room >= ctx.s(4.0f))
    {
        const ImU32 ink = engaged ? onText : offText;
        const float natural = font->CalcTextSizeA(size, FLT_MAX, 0.0f, label).x;
        if (natural <= room)
        {
            text(ctx, font, size, ImVec2(dividerX, tl.y + (rowHeight - size) * 0.5f - ctx.s(1.0f)), room, ink,
                 label);
        }
        else
        {
            size *= std::max(0.7f, room / natural);
            const float fitted = font->CalcTextSizeA(size, FLT_MAX, 0.0f, label).x;
            const ImVec2 at(onPixel(fitted <= room ? dividerX + (room - fitted) * 0.5f : dividerX),
                            onPixel(tl.y + (rowHeight - size) * 0.5f - ctx.s(1.0f)));
            const ImVec4 clip(dividerX, tl.y, labelRight, br.y);
            ctx.dl->AddText(font, size, at, ink, label, nullptr, 0.0f, &clip);
        }
    }

    return result;
}

// --------------------------------------------------------------------------------------------------------------------

void meterBackground(const Context& ctx, const ImVec2 tl, const ImVec2 br,
                     const MeterStyle& style)
{
    const Theme& theme = *ctx.theme;
    const float height = br.y - tl.y;

    ctx.dl->AddRectFilled(tl, br, theme.meterBack, ctx.s(1.5f));

    if (style.segments)
    {
        const int segments = std::min(30, std::max(8, (int) (height / ctx.s(3.5f))));
        for (int i = 1; i < segments; ++i)
        {
            const float y = tl.y + height * ((float) i / (float) segments);
            ctx.dl->AddRectFilled(ImVec2(tl.x + ctx.s(1.0f), y),
                                  ImVec2(br.x - ctx.s(1.0f), y + ctx.s(0.8f)), theme.meterSegment);
        }
    }

    ctx.dl->AddRect(tl, br, theme.meterBorder, ctx.s(1.5f), 0, ctx.s(0.5f));
}

void meterBar(const Context& ctx, const ImVec2 tl, const ImVec2 br, const float db,
              const float peakDb, const MeterStyle& style)
{
    const Theme& theme = *ctx.theme;
    const Range& range = style.scale != nullptr ? *style.scale : defaultFaderRange();
    const float height = br.y - tl.y;

    const auto yForDb = [&](const float value) {
        return br.y - height * range.toNorm(std::min(range.end, std::max(range.start, value)));
    };

    const float fillTop = yForDb(db);
    if (fillTop < br.y - 0.5f)
    {
        const ImU32 tip = db >= style.hotDb ? theme.meterHigh
                        : (db >= style.midDb ? theme.meterMid : theme.meterLow);

        if (style.glow)
            ctx.dl->AddRectFilled(ImVec2(tl.x - ctx.s(1.5f), fillTop - ctx.s(1.5f)),
                                  ImVec2(br.x + ctx.s(1.5f), br.y + ctx.s(1.5f)),
                                  withAlpha(tip, 0.20f), ctx.s(2.0f));

        const float hotTop = yForDb(style.hotDb);
        const float midTop = yForDb(style.midDb);
        const auto band = [&](const float top, const float bottom, const ImU32 colour) {
            const float a = std::max(top, fillTop);
            if (a < bottom - 0.25f)
                ctx.dl->AddRectFilled(ImVec2(tl.x, a), ImVec2(br.x, bottom), colour);
        };

        band(tl.y, hotTop, theme.meterHigh);
        band(hotTop, midTop, theme.meterMid);
        band(midTop, br.y, theme.meterLow);
    }

    if (peakDb > range.start + 1.0f)
    {
        const float y = yForDb(peakDb);
        ctx.dl->AddRectFilled(ImVec2(tl.x, y - ctx.s(0.7f)), ImVec2(br.x, y + ctx.s(0.7f)),
                              peakDb >= style.hotDb ? theme.peakTickHot : theme.peakTick);
    }
}

void meter(const Context& ctx, const ImVec2 tl, const ImVec2 br, const float db,
           const float peakDb, const MeterStyle& style)
{
    meterBackground(ctx, tl, br, style);
    meterBar(ctx, tl, br, db, peakDb, style);
}

GainReductionResult gainReduction(Context& ctx, const char* const id, const ImVec2 tl,
                                  const ImVec2 br, const float reductionDb,
                                  const float threshold, const GainReductionStyle& style)
{
    const Theme& theme = *ctx.theme;
    GainReductionResult result;
    result.threshold = threshold;

    const float height = br.y - tl.y;
    const float barRight = style.handle ? br.x - ctx.s(style.handleWidth) : br.x;

    ctx.dl->AddRectFilled(tl, ImVec2(barRight, br.y), theme.grBack, ctx.s(2.0f));

    const float fraction = clamp01(-reductionDb / std::max(1.0e-3f, -style.floorDb));
    if (fraction > 0.001f)
    {
        const float bottom = tl.y + height * fraction;
        const int segments = std::max(1, style.segments);
        for (int i = 0; i < segments; ++i)
        {
            const float a = tl.y + height * ((float) i / (float) segments);
            const float b = tl.y + height * ((float) (i + 1) / (float) segments) - ctx.s(0.6f);
            if (a >= bottom)
                break;
            ctx.dl->AddRectFilled(ImVec2(tl.x + ctx.s(1.0f), a),
                                  ImVec2(barRight - ctx.s(1.0f), std::min(b, bottom)),
                                  lerpColour(theme.grLow, theme.grHigh,
                                             (float) i / (float) std::max(1, segments - 1)));
        }
    }

    ctx.dl->AddRect(tl, ImVec2(barRight, br.y), theme.meterBorder, ctx.s(2.0f), 0, ctx.s(0.5f));

    if (!style.handle)
        return result;

    const Range& range = style.scale != nullptr ? *style.scale : defaultFaderRange();
    const float y = br.y - height * range.toNorm(threshold);
    const bool hovered = hitArea(ctx, id, ImVec2(barRight, y - ctx.s(7.0f)),
                                 ImVec2(br.x, y + ctx.s(7.0f)));

    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f))
    {
        const float norm = clamp01((br.y - ImGui::GetIO().MousePos.y) / height);
        result.threshold = std::min(style.handleMaxDb,
                                    std::max(style.handleMinDb, range.fromNorm(norm)));
        result.changed = differs(result.threshold, threshold);
    }

    const float width = ctx.s(10.0f);
    ctx.dl->AddTriangleFilled(ImVec2(br.x, y - width * 0.6f), ImVec2(br.x, y + width * 0.6f),
                              ImVec2(barRight + ctx.s(1.0f), y),
                              hovered ? brighter(theme.grHandle, 0.4f) : theme.grHandle);
    return result;
}

// --------------------------------------------------------------------------------------------------------------------
// the analogue needle meter

float needleDeflection(const NeedleScale& scale, const float value) noexcept
{
    if (scale.customLaw != nullptr)
        return clamp01(scale.customLaw(value, scale));

    if (scale.law == NeedleLaw::amplitude)
        return clamp01(std::pow(10.0f, (value - scale.maxValue) / 20.0f));

    const float span = scale.maxValue - scale.minValue;
    if (std::fabs(span) < 1.0e-9f)
        return 0.0f;

    return clamp01((value - scale.minValue) / span);
}

void NeedleBallistics::tick(const float targetDeflection, const float deltaSeconds,
                            const float tauSeconds) noexcept
{
    const float target = clamp01(targetDeflection);

    if (deltaSeconds <= 0.0f || tauSeconds <= 0.0f)
    {
        deflection = target;
        return;
    }

    deflection += (target - deflection) * (1.0f - std::exp(-deltaSeconds / tauSeconds));
}

void NeedleBallistics::reset() noexcept
{
    deflection = 0.0f;
}

const NeedleScale& broadcastVuScale() noexcept
{
    // The printed marks of a standard VU face. -2 and +2 carry no number on a real face,
    // which is what `major` says here.
    static const NeedleTick ticks[] = {
        { -20.0f, "20", true },
        { -10.0f, "10", true },
        {  -7.0f,  "7", true },
        {  -5.0f,  "5", true },
        {  -3.0f,  "3", true },
        {  -2.0f, nullptr, false },
        {  -1.0f,  "1", true },
        {   0.0f,  "0", true },
        {   1.0f,  "1", true },
        {   2.0f, nullptr, false },
        {   3.0f,  "3", true },
    };

    static const NeedleScale scale = [] {
        NeedleScale s;
        s.ticks = ticks;
        s.tickCount = (int) (sizeof(ticks) / sizeof(ticks[0]));
        s.minValue = -20.0f;
        // +3 VU is full deflection, so the amplitude law puts 0 VU at 10^(-3/20) = 0.708
        // of the travel, which is where a VU face prints it.
        s.maxValue = 3.0f;
        s.redFrom = 0.0f;
        s.red = true;
        s.law = NeedleLaw::amplitude;
        return s;
    }();

    return scale;
}

const NeedleInnerTick* broadcastVuPercentTicks(int& count) noexcept
{
    // 0 VU reads 100%, and the percentage row is linear in amplitude, so it lands on the
    // same travel as the decibel row scaled by the deflection 0 VU sits at.
    static constexpr float atZeroVu = 0.70794578f; // 10^(-3/20)
    static const NeedleInnerTick ticks[] = {
        { 0.0f * atZeroVu, "0" },
        { 0.2f * atZeroVu, "20" },
        { 0.4f * atZeroVu, "40" },
        { 0.6f * atZeroVu, "60" },
        { 0.8f * atZeroVu, "80" },
        { 1.0f * atZeroVu, "100" },
    };

    count = (int) (sizeof(ticks) / sizeof(ticks[0]));
    return ticks;
}

const NeedleScale& gainReductionScale() noexcept
{
    static const NeedleTick ticks[] = {
        { 20.0f, "20", true },
        { 19.0f, nullptr, false },
        { 18.0f, nullptr, false },
        { 17.0f, nullptr, false },
        { 16.0f, nullptr, false },
        { 15.0f, "15", true },
        { 14.0f, nullptr, false },
        { 13.0f, nullptr, false },
        { 12.0f, nullptr, false },
        { 11.0f, nullptr, false },
        { 10.0f, "10", true },
        {  9.0f, nullptr, false },
        {  8.0f, nullptr, false },
        {  7.0f, nullptr, false },
        {  6.0f, nullptr, false },
        {  5.0f,  "5", true },
        {  4.0f, nullptr, false },
        {  3.0f, nullptr, false },
        {  2.0f, nullptr, false },
        {  1.0f, nullptr, false },
        {  0.0f,  "0", true },
    };

    static const NeedleScale scale = [] {
        NeedleScale s;
        s.ticks = ticks;
        s.tickCount = (int) (sizeof(ticks) / sizeof(ticks[0]));
        // Inverted endpoints: no reduction rests the needle at full right, and it swings
        // left as the compressor works.
        s.minValue = 20.0f;
        s.maxValue = 0.0f;
        s.law = NeedleLaw::linear;
        return s;
    }();

    return scale;
}

// Where the console's VU prints each value along its sweep, as the face it was matched
// to does: wide below -10, tight from -3 to 0, the red zone across the right third.
static float consoleVuLaw(const float value, const NeedleScale&)
{
    static const float vu[] = { -20.0f, -10.0f, -7.0f, -5.0f, -3.0f, 0.0f, 3.0f };
    static const float deflection[] = { 0.0f, 0.22f, 0.31f, 0.385f, 0.46f, 0.605f, 1.0f };
    static constexpr int kLast = (int) (sizeof(vu) / sizeof(vu[0])) - 1;

    if (!(value > vu[0]))
        return 0.0f;
    if (!(value < vu[kLast]))
        return 1.0f;

    int i = 1;
    while (i < kLast && value > vu[i])
        ++i;
    const float t = (value - vu[i - 1]) / (vu[i] - vu[i - 1]);
    return deflection[i - 1] + t * (deflection[i] - deflection[i - 1]);
}

const NeedleScale& consoleVuScale() noexcept
{
    // Numbered marks and the sub-ticks between them; 0 is numbered in black and the red
    // zone still starts there.
    static const NeedleTick ticks[] = {
        { -20.0f, "-20", true },
        { -15.0f, nullptr, false },
        { -12.0f, nullptr, false },
        { -10.0f, "10", true },
        {  -8.5f, nullptr, false },
        {  -7.0f, "7", true },
        {  -6.0f, nullptr, false },
        {  -5.0f, "5", true },
        {  -4.0f, nullptr, false },
        {  -3.0f, "3", true },
        {  -2.0f, nullptr, false },
        {  -1.0f, nullptr, false },
        {   0.0f, "0", true },
        {   1.0f, nullptr, false },
        {   2.0f, nullptr, false },
        {   3.0f, "+3", true },
    };

    static const NeedleScale scale = [] {
        NeedleScale s;
        s.ticks = ticks;
        s.tickCount = (int) (sizeof(ticks) / sizeof(ticks[0]));
        s.minValue = -20.0f;
        s.maxValue = 3.0f;
        s.redFrom = 0.0f;
        s.red = true;
        s.customLaw = consoleVuLaw;
        return s;
    }();

    return scale;
}

NeedleMeterStyle consoleVuStyle() noexcept
{
    NeedleMeterStyle s;
    s.kind = NeedleFace::console;
    s.hub = NeedleHub::chrome;
    s.face = IM_COL32(0xf6, 0xf1, 0xe3, 0xff);
    s.faceShade = IM_COL32(0xe6, 0xdc, 0xc4, 0xff);
    s.ink = IM_COL32(0x00, 0x00, 0x00, 0xff);
    s.accent = IM_COL32(0xff, 0x00, 0x00, 0xff);
    s.needle = IM_COL32(0x14, 0x14, 0x18, 0xff);
    s.secondNeedle = IM_COL32(0x8a, 0x28, 0x28, 0xff);
    s.bezel = IM_COL32(0x1a, 0x14, 0x10, 0xff);
    s.bezelInner = IM_COL32(0x2a, 0x22, 0x18, 0xff);
    s.innerInk = IM_COL32(0x5a, 0x5a, 0x60, 0xff);
    s.legend = "VU";
    s.sublegend = "OUTPUT LEVEL";
    s.startAngle = -55.0f;
    s.endAngle = 55.0f;
    s.bezelInset = 2.0f;
    s.rounding = 3.0f;
    s.peakLed = true;
    s.labelMinWidth = 88.0f;
    return s;
}

const NeedleScale& tapeMachineVuScale() noexcept
{
    // Only the numbers that still read in a shallow window; -7, -5 and -1 keep their ticks.
    static const NeedleTick ticks[] = {
        { -20.0f, "20", true },
        { -10.0f, "10", true },
        {  -7.0f, nullptr, true },
        {  -5.0f, nullptr, true },
        {  -3.0f, "3", true },
        {  -2.0f, nullptr, false },
        {  -1.0f, nullptr, true },
        {   0.0f, "0", true },
        {   1.0f, "1", true },
        {   2.0f, nullptr, false },
        {   3.0f, "3", true },
    };

    static const NeedleScale scale = [] {
        NeedleScale s;
        s.ticks = ticks;
        s.tickCount = (int) (sizeof(ticks) / sizeof(ticks[0]));
        s.minValue = -20.0f;
        s.maxValue = 3.0f;
        s.redFrom = 0.0f;
        s.red = true;
        s.law = NeedleLaw::amplitude;
        return s;
    }();

    return scale;
}

NeedleMeterStyle tapeMachineVuStyle() noexcept
{
    NeedleMeterStyle s;
    s.kind = NeedleFace::tapeMachine;
    s.hub = NeedleHub::pin;
    s.face = IM_COL32(0xf6, 0xee, 0xd6, 0xff);
    s.faceShade = IM_COL32(0xe0, 0xd4, 0xb6, 0xff);
    s.ink = IM_COL32(0x26, 0x20, 0x18, 0xff);
    s.accent = IM_COL32(0xc4, 0x2a, 0x22, 0xff);
    s.needle = IM_COL32(0x1c, 0x18, 0x12, 0xff);
    s.secondNeedle = IM_COL32(0x8a, 0x28, 0x28, 0xff);
    s.bezel = IM_COL32(0x5c, 0x48, 0x2c, 0xff);
    s.bezelInner = IM_COL32(0x38, 0x2c, 0x1e, 0xff);
    s.legend = "VU";
    s.leftMark = "-";
    s.rightMark = "+";
    // The donor meter's sweep, which leans a hair to the right of straight up.
    s.startAngle = -64.70f;
    s.endAngle = 64.79f;
    s.bezelInset = 2.5f;
    s.rounding = 2.0f;
    s.arc = false;
    s.glass = false;
    return s;
}

// The needle, its shadow and its hub, as each face draws them. The console face's numbers
// are matched to the face Dusk Studio's console validated; its chrome and lamp colours
// belong to that face rather than to a theme.
static constexpr float kDegToRad = 0.01745329252f;
static constexpr float kPi = 3.14159265359f;

static constexpr ImU32 kChromeHigh = IM_COL32(0xe8, 0xe8, 0xee, 0xff);
static constexpr ImU32 kChromeMid = IM_COL32(0x8e, 0x8e, 0x96, 0xff);
static constexpr ImU32 kChromeLow = IM_COL32(0x2a, 0x2a, 0x30, 0xff);
static constexpr ImU32 kPeakWell = IM_COL32(0x90, 0x90, 0x94, 0xff);
static constexpr ImU32 kPeakOff = IM_COL32(0x5a, 0x1a, 0x1a, 0xff);
static constexpr ImU32 kPeakRim = IM_COL32(0x20, 0x10, 0x10, 0xff);
static constexpr ImU32 kPeakOn = IM_COL32(0xff, 0x30, 0x30, 0xff);
static constexpr ImU32 kBladeShadow = IM_COL32(0x00, 0x00, 0x00, 0x33);

namespace {

// What a needle swings over: where it pivots, how far it reaches, and how much wider than
// tall its arc is drawn, since a tape window is wider than the circle that fits its height.
struct Dial {
    ImVec2 pivot;
    float radius;
    float stretch;
    float start; // radians from straight up
    float end;
};

struct NeedleColours {
    ImU32 face, faceShade, ink, accent, needle, second, innerInk, bezelInner;
};

} // namespace

static float dialAngle(const Dial& dial, const float deflection) noexcept
{
    return dial.start + clamp01(deflection) * (dial.end - dial.start);
}

static ImVec2 dialPoint(const Dial& dial, const float r, const float angle) noexcept
{
    return ImVec2(dial.pivot.x + std::sin(angle) * r * dial.stretch, dial.pivot.y - std::cos(angle) * r);
}

static float pointDistance(const ImVec2 a, const ImVec2 b) noexcept
{
    const float dx = a.x - b.x;
    const float dy = a.y - b.y;
    return std::sqrt(dx * dx + dy * dy);
}

// `amount` of black laid over a colour, its own alpha kept.
static ImU32 underShade(const ImU32 colour, const float amount) noexcept
{
    const float k = 1.0f - clamp01(amount);
    return IM_COL32((int) ((float) channel(colour, IM_COL32_R_SHIFT) * k),
                    (int) ((float) channel(colour, IM_COL32_G_SHIFT) * k),
                    (int) ((float) channel(colour, IM_COL32_B_SHIFT) * k),
                    channel(colour, IM_COL32_A_SHIFT));
}

static void centredText(ImDrawList* const dl, ImFont* const font, const float size, const ImVec2 centre,
                        const ImU32 colour, const char* const str)
{
    if (font == nullptr || str == nullptr || *str == 0)
        return;
    const ImVec2 extent = font->CalcTextSizeA(size, FLT_MAX, 0.0f, str);
    dl->AddText(font, size, ImVec2(onPixel(centre.x - extent.x * 0.5f), onPixel(centre.y - extent.y * 0.5f)),
                colour, str);
}

static void strokeDialArc(ImDrawList* const dl, const Dial& dial, const float r, const float from,
                          const float to, const ImU32 colour, const float thickness)
{
    const int segments = std::max(4, (int) (std::fabs(to - from) * 48.0f));
    for (int i = 0; i <= segments; ++i)
        dl->PathLineTo(dialPoint(dial, r, dialAngle(dial, from + (to - from) * ((float) i / (float) segments))));
    dl->PathStroke(colour, 0, thickness);
}

// A blade tapering from the pivot to its tip, its shadow laid first.
static void drawBlade(ImDrawList* const dl, const Dial& dial, const float angle, const float tipRadius,
                      const float halfWidth, const ImU32 colour, const ImVec2 shadowOffset)
{
    const ImVec2 tip = dialPoint(dial, tipRadius, angle);
    const ImVec2 across(std::cos(angle) * halfWidth * dial.stretch, std::sin(angle) * halfWidth);
    const ImVec2 left(dial.pivot.x + across.x, dial.pivot.y + across.y);
    const ImVec2 right(dial.pivot.x - across.x, dial.pivot.y - across.y);
    dl->AddTriangleFilled(left + shadowOffset, tip + shadowOffset, right + shadowOffset, kBladeShadow);
    dl->AddTriangleFilled(left, tip, right, colour);
}

// Gradients ImGui has no primitive for, shaded per vertex: linear interpolation between
// grid points is close enough to a radial fill at the grid sizes used here.
template <typename ColourAt>
static void meshRect(ImDrawList* const dl, const ImVec2 tl, const ImVec2 br, const int columns,
                     const int rows, const ColourAt& colourAt)
{
    dl->PrimReserve(columns * rows * 6, (columns + 1) * (rows + 1));
    const unsigned int base = dl->_VtxCurrentIdx;
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();

    for (int y = 0; y <= rows; ++y)
        for (int x = 0; x <= columns; ++x)
        {
            const ImVec2 p(tl.x + (br.x - tl.x) * ((float) x / (float) columns),
                           tl.y + (br.y - tl.y) * ((float) y / (float) rows));
            dl->PrimWriteVtx(p, uv, colourAt(p));
        }

    for (int y = 0; y < rows; ++y)
        for (int x = 0; x < columns; ++x)
        {
            const unsigned int a = base + (unsigned int) (y * (columns + 1) + x);
            const unsigned int c = a + (unsigned int) (columns + 1);
            dl->PrimWriteIdx((ImDrawIdx) a);
            dl->PrimWriteIdx((ImDrawIdx) (a + 1));
            dl->PrimWriteIdx((ImDrawIdx) (c + 1));
            dl->PrimWriteIdx((ImDrawIdx) a);
            dl->PrimWriteIdx((ImDrawIdx) (c + 1));
            dl->PrimWriteIdx((ImDrawIdx) c);
        }
}

// A disc, or the part of one between two angles, shaded per vertex on four rings.
template <typename ColourAt>
static void meshSector(ImDrawList* const dl, const ImVec2 centre, const float radius, const float from,
                       const float to, const int segments, const ColourAt& colourAt)
{
    static constexpr int kRings = 4;
    dl->PrimReserve(segments * 3 + (kRings - 1) * segments * 6, 1 + kRings * (segments + 1));
    const unsigned int base = dl->_VtxCurrentIdx;
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();

    dl->PrimWriteVtx(centre, uv, colourAt(centre));
    for (int ring = 1; ring <= kRings; ++ring)
        for (int i = 0; i <= segments; ++i)
        {
            const float angle = from + (to - from) * ((float) i / (float) segments);
            const float r = radius * ((float) ring / (float) kRings);
            const ImVec2 p(centre.x + std::cos(angle) * r, centre.y + std::sin(angle) * r);
            dl->PrimWriteVtx(p, uv, colourAt(p));
        }

    const auto at = [&](const int ring, const int i) {
        return (ImDrawIdx) (base + 1u + (unsigned int) ((ring - 1) * (segments + 1) + i));
    };
    for (int i = 0; i < segments; ++i)
    {
        dl->PrimWriteIdx((ImDrawIdx) base);
        dl->PrimWriteIdx(at(1, i));
        dl->PrimWriteIdx(at(1, i + 1));
    }
    for (int ring = 1; ring < kRings; ++ring)
        for (int i = 0; i < segments; ++i)
        {
            dl->PrimWriteIdx(at(ring, i));
            dl->PrimWriteIdx(at(ring + 1, i));
            dl->PrimWriteIdx(at(ring + 1, i + 1));
            dl->PrimWriteIdx(at(ring, i));
            dl->PrimWriteIdx(at(ring + 1, i + 1));
            dl->PrimWriteIdx(at(ring, i + 1));
        }
}

static ImU32 chromeAt(const ImVec2 p, const ImVec2 light, const float span) noexcept
{
    const float t = clamp01(pointDistance(p, light) / std::max(1.0e-3f, span));
    return t < 0.55f ? lerpColour(kChromeHigh, kChromeMid, t / 0.55f)
                     : lerpColour(kChromeMid, kChromeLow, (t - 0.55f) / 0.45f);
}

// The dome the needles pivot on: the top half of a chrome disc, lit from the upper left.
static void chromeDome(const Context& ctx, const ImVec2 pivot, const float radius)
{
    const ImVec2 light(pivot.x - radius * 0.4f, pivot.y - radius * 0.7f);
    const float span = pointDistance(light, ImVec2(pivot.x + radius * 0.7f, pivot.y));
    meshSector(ctx.dl, pivot, radius, kPi, kPi * 2.0f, 12,
               [&](const ImVec2 p) { return chromeAt(p, light, span); });
    ctx.dl->PathArcTo(pivot, radius, kPi, kPi * 2.0f, 16);
    ctx.dl->PathStroke(kChromeLow, ImDrawFlags_Closed, ctx.s(0.8f));
}

static void drawHub(const Context& ctx, const NeedleHub hub, const ImVec2 pivot, const float dialRadius,
                    const NeedleColours& colours)
{
    ImDrawList* const dl = ctx.dl;

    switch (hub)
    {
    case NeedleHub::mound:
        dl->AddCircleFilled(ImVec2(pivot.x, pivot.y + ctx.s(1.0f)), ctx.s(8.0f), withAlpha(colours.ink, 0.35f), 20);
        dl->AddCircleFilled(pivot, ctx.s(4.6f), colours.needle, 18);
        dl->AddCircleFilled(ImVec2(pivot.x - ctx.s(1.2f), pivot.y - ctx.s(1.4f)), ctx.s(1.5f),
                            withAlpha(brighter(colours.face, 0.4f), 0.6f), 10);
        break;

    case NeedleHub::chrome:
    {
        // The cap over the needles' bases, the moving counterpart of the dome below them.
        const float radius = std::max(ctx.s(3.0f), dialRadius * 0.085f);
        const ImVec2 light(pivot.x - radius * 0.4f, pivot.y - radius * 0.5f);
        const float span = pointDistance(light, ImVec2(pivot.x + radius * 0.5f, pivot.y));
        meshSector(dl, pivot, radius, 0.0f, kPi * 2.0f, 20,
                   [&](const ImVec2 p) { return chromeAt(p, light, span); });
        dl->AddCircle(pivot, radius, kChromeLow, 0, ctx.s(0.7f));
        dl->AddCircleFilled(ImVec2(pivot.x - radius * 0.1f, pivot.y - radius * 0.3f), radius * 0.25f,
                            IM_COL32(0xff, 0xff, 0xff, 0x99), 10);
        break;
    }

    case NeedleHub::pin:
    {
        const float radius = ctx.s(1.35f);
        dl->AddCircleFilled(pivot, radius + ctx.s(0.6f), IM_COL32(0x28, 0x20, 0x16, 0x5a), 12);
        dl->AddCircleFilled(pivot, radius, colours.needle, 12);
        dl->AddCircleFilled(ImVec2(pivot.x - ctx.s(0.25f), pivot.y - ctx.s(0.25f)),
                            std::max(0.3f, radius - ctx.s(0.9f)), IM_COL32(0x96, 0x8c, 0x78, 0x96), 8);
        break;
    }
    }
}

// The PEAK lamp in the face's top-right corner: the well is printed with the face, the
// light drawn over everything else, glass included.
static ImVec2 peakLampCentre(const Context& ctx, const ImVec2 faceTl, const ImVec2 faceBr, const float dialRadius,
                             float& radius)
{
    radius = std::max(ctx.s(2.0f), dialRadius * 0.05f);
    const float margin = std::max(ctx.s(4.0f), dialRadius * 0.06f);
    return ImVec2(faceBr.x - margin - radius, faceTl.y + margin + radius);
}

static void peakWell(const Context& ctx, const ImVec2 centre, const float radius)
{
    ctx.dl->AddCircleFilled(centre, radius + ctx.s(1.0f), kPeakWell, 16);
    ctx.dl->AddCircleFilled(centre, radius, kPeakOff, 16);
    ctx.dl->AddCircle(centre, radius, kPeakRim, 16, ctx.s(0.5f));
}

static void peakLight(const Context& ctx, const ImVec2 centre, const float radius)
{
    ctx.dl->AddCircleFilled(centre, radius, kPeakOn, 16);
    ctx.dl->AddCircleFilled(centre, radius * 1.5f, withAlpha(kPeakOn, 0.35f), 20);
}

static void cornerMarks(const Context& ctx, ImFont* const font, const float size, const ImVec2 faceTl,
                        const ImVec2 faceBr, const NeedleMeterStyle& style, const NeedleColours& colours,
                        const float inset)
{
    if (style.leftMark != nullptr)
        centredText(ctx.dl, font, size, ImVec2(faceTl.x + inset + ctx.s(4.0f), faceTl.y + ctx.s(1.0f) + size * 0.6f),
                    colours.ink, style.leftMark);
    if (style.rightMark != nullptr)
        centredText(ctx.dl, font, size, ImVec2(faceBr.x - inset - ctx.s(4.0f), faceTl.y + ctx.s(1.0f) + size * 0.6f),
                    colours.accent, style.rightMark);
}

// --------------------------------------------------------------------------------------------------------------------

static void plainNeedleMeter(const Context& ctx, const ImVec2 tl, const ImVec2 br, const NeedleReading& reading,
                             const NeedleScale& scale, const NeedleMeterStyle& style, const NeedleColours& colours,
                             ImFont* const font, ImFont* const legendFont)
{
    ImDrawList* const dl = ctx.dl;
    const ImU32 face = colours.face;
    const ImU32 ink = colours.ink;
    const ImU32 accent = colours.accent;

    // The housing, when one was asked for; the face keeps whatever is left.
    ImVec2 faceTl = tl;
    ImVec2 faceBr = br;

    if (style.bezel != 0)
    {
        const float inset = ctx.s(style.bezelInset);
        dl->AddRectFilled(tl, br, style.bezel, ctx.s(style.rounding + 3.0f));
        dl->AddRect(tl, br, darker(style.bezel, 0.45f), ctx.s(style.rounding + 3.0f), 0,
                    ctx.s(1.2f));
        // Two rails, light along the top and dark along the bottom, are enough to read as
        // a machined housing without the four-quad bevel each faceplate had of its own.
        dl->AddLine(ImVec2(tl.x + inset, tl.y + inset * 0.5f),
                    ImVec2(br.x - inset, tl.y + inset * 0.5f),
                    withAlpha(brighter(style.bezel, 0.45f), 0.75f), ctx.s(1.4f));
        dl->AddLine(ImVec2(tl.x + inset, br.y - inset * 0.5f),
                    ImVec2(br.x - inset, br.y - inset * 0.5f),
                    withAlpha(darker(style.bezel, 0.55f), 0.75f), ctx.s(1.4f));

        faceTl = ImVec2(tl.x + inset, tl.y + inset);
        faceBr = ImVec2(br.x - inset, br.y - inset);
    }

    if (faceBr.x - faceTl.x < 4.0f || faceBr.y - faceTl.y < 4.0f)
        return;

    const float rounding = ctx.s(style.rounding);
    dl->AddRectFilled(faceTl, faceBr, face, rounding);
    dl->AddRectFilledMultiColor(faceTl, faceBr, withAlpha(face, 0.0f), withAlpha(face, 0.0f),
                                withAlpha(colours.faceShade, 0.85f), withAlpha(colours.faceShade, 0.85f));
    dl->AddRect(faceTl, faceBr, withAlpha(darker(face, 0.55f), 0.7f), rounding, 0, ctx.s(0.9f));

    // The pivot sits just below the face so the swing fills it, which is how a real meter
    // is built and why the numbers arc rather than sitting on a line.
    const float faceWidth = faceBr.x - faceTl.x;
    const float faceHeight = faceBr.y - faceTl.y;
    const ImVec2 pivot(faceTl.x + faceWidth * 0.5f, faceBr.y - ctx.s(5.0f));
    const float radius = std::min(faceWidth * 0.48f, faceHeight * 0.94f);
    const bool showLabels = !(br.x - tl.x < ctx.s(style.labelMinWidth));

    const float startAngle = style.startAngle * 0.01745329f;
    const float endAngle = style.endAngle * 0.01745329f;
    const auto angleFor = [&](const float d) {
        return startAngle + clamp01(d) * (endAngle - startAngle);
    };
    // Angles are measured from straight up so a face reads the way it is described.
    const auto pointAt = [&](const float r, const float angle) {
        return ImVec2(pivot.x + std::sin(angle) * r, pivot.y - std::cos(angle) * r);
    };

    const float arcRadius = radius * 0.90f;

    if (style.arc)
    {
        // PathArcTo measures from the positive x axis, so the same angle is a quarter turn
        // back from the one the ticks use.
        dl->PathArcTo(pivot, arcRadius, startAngle - 1.5707963f, endAngle - 1.5707963f, 40);
        dl->PathStroke(withAlpha(ink, 0.55f), 0, ctx.s(0.9f));
    }

    if (scale.red)
    {
        const float redStart = needleDeflection(scale, scale.redFrom);
        if (redStart < 0.999f)
        {
            dl->PathArcTo(pivot, arcRadius, angleFor(redStart) - 1.5707963f, endAngle - 1.5707963f,
                          20);
            dl->PathStroke(accent, 0, ctx.s(2.6f));
        }
    }

    const float labelSize = ctx.s(style.labelSize);

    for (int i = 0; i < scale.tickCount; ++i)
    {
        const NeedleTick& tick = scale.ticks[i];
        const float d = needleDeflection(scale, tick.value);
        const float angle = angleFor(d);
        const bool hot = scale.red && ((scale.maxValue >= scale.minValue) ? tick.value > scale.redFrom
                                                                         : tick.value < scale.redFrom);
        const ImU32 colour = hot ? accent : ink;

        dl->AddLine(pointAt(arcRadius, angle),
                    pointAt(arcRadius + ctx.s(tick.major ? 6.0f : 4.0f), angle),
                    colour, ctx.s(tick.major ? 1.5f : 0.9f));

        if (showLabels)
            centredText(dl, font, labelSize, pointAt(radius * 0.79f, angle), colour, tick.label);
    }

    const float innerSize = ctx.s(style.innerLabelSize);
    if (showLabels)
        for (int i = 0; i < scale.innerTickCount; ++i)
            centredText(dl, font, innerSize, pointAt(radius * 0.59f, angleFor(scale.innerTicks[i].deflection)),
                        colours.innerInk, scale.innerTicks[i].label);

    const float legendSize = ctx.s(style.legendSize);
    if (showLabels && style.legend != nullptr)
        text(ctx, legendFont, legendSize,
             ImVec2(faceTl.x, pivot.y - radius * 0.46f - legendSize * 0.5f), faceWidth, ink,
             style.legend);
    if (showLabels && style.sublegend != nullptr)
        text(ctx, legendFont, innerSize,
             ImVec2(faceTl.x, pivot.y - radius * 0.46f + legendSize * 0.6f), faceWidth, colours.innerInk,
             style.sublegend);
    if (style.leftMark != nullptr)
        text(ctx, font, legendSize, ImVec2(faceTl.x + ctx.s(6.0f), faceTl.y + ctx.s(2.0f)),
             ctx.s(16.0f), ink, style.leftMark);
    if (style.rightMark != nullptr)
        text(ctx, font, legendSize,
             ImVec2(faceBr.x - ctx.s(22.0f), faceTl.y + ctx.s(2.0f)), ctx.s(16.0f), accent,
             style.rightMark);

    float lampRadius = 0.0f;
    const ImVec2 lamp = peakLampCentre(ctx, faceTl, faceBr, radius, lampRadius);
    if (style.peakLed)
        peakWell(ctx, lamp, lampRadius);

    if (style.hub == NeedleHub::chrome)
        chromeDome(ctx, pivot, std::max(ctx.s(4.0f), radius * 0.10f));

    // The needle: a shadow offset down-right, then a tapered blade.
    const auto needle = [&](const float deflection, const ImU32 colour) {
        const float angle = angleFor(deflection);
        const ImVec2 tip = pointAt(radius * 0.94f, angle);

        dl->AddLine(ImVec2(pivot.x + ctx.s(2.0f), pivot.y + ctx.s(1.2f)),
                    ImVec2(tip.x + ctx.s(2.0f), tip.y + ctx.s(1.2f)),
                    withAlpha(ink, 0.28f), ctx.s(3.6f));

        const float halfWidth = ctx.s(1.7f);
        const float across = angle + 1.5707963f;
        dl->AddTriangleFilled(ImVec2(pivot.x + std::sin(across) * halfWidth,
                                     pivot.y - std::cos(across) * halfWidth),
                              tip,
                              ImVec2(pivot.x - std::sin(across) * halfWidth,
                                     pivot.y + std::cos(across) * halfWidth),
                              colour);
    };

    if (reading.hasSecond)
        needle(reading.second, colours.second);
    needle(reading.deflection, colours.needle);
    drawHub(ctx, style.hub, pivot, radius, colours);

    if (style.glass)
        dl->AddRectFilledMultiColor(ImVec2(faceTl.x + ctx.s(3.0f), faceTl.y + ctx.s(2.0f)),
                                    ImVec2(faceBr.x - ctx.s(3.0f),
                                           faceTl.y + faceHeight * 0.24f),
                                    IM_COL32(255, 255, 255, 34), IM_COL32(255, 255, 255, 34),
                                    IM_COL32(255, 255, 255, 0), IM_COL32(255, 255, 255, 0));

    if (style.peakLed && reading.peak)
        peakLight(ctx, lamp, lampRadius);
}

static void consoleNeedleMeter(const Context& ctx, const ImVec2 tl, const ImVec2 br, const NeedleReading& reading,
                               const NeedleScale& scale, const NeedleMeterStyle& style, const NeedleColours& colours,
                               ImFont* const font, ImFont* const legendFont)
{
    ImDrawList* const dl = ctx.dl;
    const float width = br.x - tl.x;
    const float height = br.y - tl.y;
    const float inset = ctx.s(style.bezelInset);
    if (width < inset * 2.0f + 4.0f || height < inset * 2.0f + 4.0f)
        return;

    const bool showLabels = !(width < ctx.s(style.labelMinWidth));
    const float corner = std::min(ctx.s(style.rounding), std::min(width, height) * 0.06f);
    const ImVec2 faceTl(tl.x + inset, tl.y + inset);
    const ImVec2 faceBr(br.x - inset, br.y - inset);

    if (style.bezel != 0)
    {
        dl->AddRectFilled(tl, br, style.bezel, corner);
        dl->AddRectFilled(ImVec2(tl.x + ctx.s(1.0f), tl.y + ctx.s(1.0f)), ImVec2(br.x - ctx.s(1.0f), br.y - ctx.s(1.0f)),
                          colours.bezelInner, corner * 0.85f);
    }

    // The arc is fitted to the face: as wide as leaves room for the numbers past its
    // ends, and low enough to leave a band above it for the numbers over its ticks.
    // Without numbers it widens into the room they would have taken.
    const float halfSweep = std::max(std::fabs(style.startAngle), std::fabs(style.endAngle)) * kDegToRad;
    const ImVec2 safeTl(tl.x + ctx.s(6.0f), tl.y + ctx.s(4.0f));
    const ImVec2 safeBr(br.x - ctx.s(6.0f), br.y - ctx.s(4.0f));
    const float margin = showLabels ? ctx.s(14.0f) : ctx.s(2.0f);
    const float byWidth = ((safeBr.x - safeTl.x) * 0.5f - margin) / std::max(0.001f, std::sin(halfSweep));
    const float byHeight = std::max(ctx.s(1.0f), safeBr.y - safeTl.y - ctx.s(14.0f));

    // A dial smaller than this has no room for its ticks inside the face; the face is drawn
    // bare rather than the dial forced out over whatever is beside the meter.
    const bool dialFits = !(std::min(byWidth, byHeight) < ctx.s(10.0f));

    Dial dial;
    dial.pivot = ImVec2((safeTl.x + safeBr.x) * 0.5f, safeBr.y - ctx.s(4.0f));
    dial.radius = std::max(ctx.s(1.0f), std::min(byWidth, byHeight));
    dial.stretch = 1.0f;
    dial.start = style.startAngle * kDegToRad;
    dial.end = style.endAngle * kDegToRad;
    const float radius = dial.radius;

    // Warm cream lit from just above the pivot out to an aged rim, the corners darkened
    // by a vignette.
    const ImVec2 glow(dial.pivot.x, dial.pivot.y - radius * 0.35f);
    const float glowSpan = std::max(1.0f, pointDistance(glow, faceTl));
    const ImVec2 faceCentre((faceTl.x + faceBr.x) * 0.5f, (faceTl.y + faceBr.y) * 0.5f);
    const float vignetteSpan = std::max(1.0f, pointDistance(faceCentre, ImVec2(faceTl.x, faceBr.y)));
    meshRect(dl, faceTl, faceBr, 16, 10, [&](const ImVec2 p) {
        return underShade(lerpColour(colours.face, colours.faceShade, pointDistance(p, glow) / glowSpan),
                          0.2f * clamp01(pointDistance(p, faceCentre) / vignetteSpan));
    });

    // The mesh is square-cornered; the lip of the bezel rounds it off.
    const float faceRounding = corner * 0.7f;
    if (style.bezel != 0)
        dl->AddRect(ImVec2(faceTl.x - ctx.s(0.5f), faceTl.y - ctx.s(0.5f)),
                    ImVec2(faceBr.x + ctx.s(0.5f), faceBr.y + ctx.s(0.5f)), colours.bezelInner,
                    faceRounding + ctx.s(0.5f), 0, ctx.s(1.0f));

    // The face set back behind the bezel: a shadow along its top.
    const ImU32 shadow = withAlpha(IM_COL32(0x12, 0x0d, 0x09, 0xff), 0.45f);
    dl->AddRectFilledMultiColor(faceTl, ImVec2(faceBr.x, std::min(faceBr.y, faceTl.y + radius * 0.18f)),
                                shadow, shadow, IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0));

    if (!dialFits)
        return;

    // Ticks rise from a baseline arc and the numbers stand over them.
    const float baseline = radius * 0.78f;
    const float majorLength = radius * 0.12f;
    const float minorLength = radius * 0.06f;
    const float stroke = std::max(ctx.s(1.0f), radius * 0.025f);

    if (style.arc)
        strokeDialArc(dl, dial, baseline, 0.0f, 1.0f, colours.ink, stroke);
    if (scale.red)
    {
        const float redStart = needleDeflection(scale, scale.redFrom);
        if (redStart < 0.999f)
            strokeDialArc(dl, dial, baseline, redStart, 1.0f, colours.accent, stroke);
    }

    const float labelSize = std::min(std::max(radius * 0.13f, ctx.s(6.0f)), ctx.s(11.0f));
    for (int i = 0; i < scale.tickCount; ++i)
    {
        const NeedleTick& tick = scale.ticks[i];
        const float angle = dialAngle(dial, needleDeflection(scale, tick.value));
        const bool hot = scale.red && ((scale.maxValue >= scale.minValue) ? tick.value > scale.redFrom
                                                                         : tick.value < scale.redFrom);
        const ImU32 colour = hot ? colours.accent : colours.ink;

        dl->AddLine(dialPoint(dial, baseline, angle),
                    dialPoint(dial, baseline + (tick.major ? majorLength : minorLength), angle), colour,
                    ctx.s(tick.major ? 1.5f : 1.0f));

        if (showLabels && tick.label != nullptr && font != nullptr)
        {
            const ImVec2 top = dialPoint(dial, baseline + majorLength, angle);
            const ImVec2 extent = font->CalcTextSizeA(labelSize, FLT_MAX, 0.0f, tick.label);
            dl->AddText(font, labelSize,
                        ImVec2(onPixel(top.x - extent.x * 0.5f), onPixel(top.y - ctx.s(1.5f) - extent.y)),
                        colour, tick.label);
        }
    }

    if (showLabels)
        for (int i = 0; i < scale.innerTickCount; ++i)
            centredText(dl, font, labelSize * 0.8f,
                        dialPoint(dial, baseline - labelSize, dialAngle(dial, scale.innerTicks[i].deflection)),
                        colours.innerInk, scale.innerTicks[i].label);

    const float domeRadius = std::max(ctx.s(4.0f), radius * 0.10f);
    if (style.hub == NeedleHub::chrome)
        chromeDome(ctx, dial.pivot, domeRadius);

    float lampRadius = 0.0f;
    const ImVec2 lamp = peakLampCentre(ctx, faceTl, faceBr, radius, lampRadius);
    if (style.peakLed)
        peakWell(ctx, lamp, lampRadius);

    if (showLabels)
    {
        const float legendSize = std::min(std::max(radius * 0.18f, ctx.s(10.0f)), ctx.s(18.0f));
        const float legendBox = legendSize * 1.15f;
        const float legendY = dial.pivot.y - domeRadius - legendBox * 0.5f - radius * 0.04f;
        centredText(dl, legendFont, legendSize, ImVec2(dial.pivot.x, legendY), colours.ink, style.legend);

        const float sublegendSize = std::min(std::max(radius * 0.085f, ctx.s(5.0f)), ctx.s(9.0f));
        centredText(dl, legendFont, sublegendSize,
                    ImVec2(dial.pivot.x, legendY + legendBox * 0.5f + sublegendSize * 0.7f), colours.innerInk,
                    style.sublegend);
    }
    cornerMarks(ctx, font, labelSize, faceTl, faceBr, style, colours, ctx.s(2.0f));

    // Convex glass over the print: a sheen fading from the top-left corner towards the
    // centre, and a meniscus along the top.
    if (style.glass)
    {
        const float faceWidth = faceBr.x - faceTl.x;
        const float faceHeight = faceBr.y - faceTl.y;
        const ImVec2 axis(faceCentre.x - faceTl.x, faceCentre.y - faceTl.y);
        const float axisLength = std::max(1.0f, axis.x * axis.x + axis.y * axis.y);
        const auto sheen = [&](const ImVec2 p) {
            const float t = clamp01(((p.x - faceTl.x) * axis.x + (p.y - faceTl.y) * axis.y) / axisLength);
            return withAlpha(IM_COL32(0xff, 0xff, 0xff, 0xff), 0.18f * (1.0f - t));
        };
        const ImVec2 corners[3] = { faceTl, ImVec2(faceTl.x + faceWidth * 0.62f, faceTl.y),
                                    ImVec2(faceTl.x, faceTl.y + faceHeight * 0.62f) };
        const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
        dl->PrimReserve(3, 3);
        const unsigned int base = dl->_VtxCurrentIdx;
        for (int i = 0; i < 3; ++i)
        {
            dl->PrimWriteVtx(corners[i], uv, sheen(corners[i]));
            dl->PrimWriteIdx((ImDrawIdx) (base + (unsigned int) i));
        }
        dl->AddLine(ImVec2(faceTl.x + corner, faceTl.y + ctx.s(1.2f)),
                    ImVec2(faceBr.x - corner, faceTl.y + ctx.s(1.2f)), IM_COL32(0xff, 0xff, 0xff, 0x1f),
                    ctx.s(1.0f));
    }

    const float tipRadius = baseline - radius * 0.02f;
    const float halfWidth = std::max(ctx.s(1.1f), radius * 0.020f);
    const ImVec2 shadowOffset(ctx.s(1.0f), ctx.s(1.5f));
    if (reading.hasSecond)
        drawBlade(dl, dial, dialAngle(dial, reading.second), tipRadius, halfWidth, colours.second, shadowOffset);
    drawBlade(dl, dial, dialAngle(dial, reading.deflection), tipRadius, halfWidth, colours.needle, shadowOffset);
    drawHub(ctx, style.hub, dial.pivot, radius, colours);

    if (style.peakLed && reading.peak)
        peakLight(ctx, lamp, lampRadius);
}

static void tapeMachineNeedleMeter(const Context& ctx, const ImVec2 tl, const ImVec2 br,
                                   const NeedleReading& reading, const NeedleScale& scale,
                                   const NeedleMeterStyle& style, const NeedleColours& colours, ImFont* const font,
                                   ImFont* const legendFont)
{
    ImDrawList* const dl = ctx.dl;
    const float inset = ctx.s(style.bezelInset);
    const ImVec2 faceTl(tl.x + inset, tl.y + inset);
    const ImVec2 faceBr(br.x - inset, br.y - inset);

    if (style.bezel != 0)
    {
        // A brass frame: its outer edge, a polished face lit from the top left, and the
        // dark lip the window sits in.
        const float rounding = ctx.s(style.rounding);
        dl->AddRectFilled(tl, br, style.bezel, rounding);
        const ImVec2 brassTl(tl.x + ctx.s(0.7f), tl.y + ctx.s(0.7f));
        const ImVec2 brassBr(br.x - ctx.s(0.7f), br.y - ctx.s(0.7f));
        const ImU32 lit = IM_COL32(0xaa, 0x8e, 0x64, 0xff);
        const ImU32 dim = IM_COL32(0x78, 0x60, 0x3c, 0xff);
        const float dx = brassBr.x - brassTl.x;
        const float dy = brassBr.y - brassTl.y;
        const float span = std::max(1.0e-3f, dx * dx + dy * dy);
        dl->AddRectFilledMultiColor(brassTl, brassBr, lit, lerpColour(lit, dim, dx * dx / span), dim,
                                    lerpColour(lit, dim, dy * dy / span));
        dl->AddRectFilled(ImVec2(tl.x + ctx.s(1.5f), tl.y + ctx.s(1.5f)), ImVec2(br.x - ctx.s(1.5f), br.y - ctx.s(1.5f)),
                          colours.bezelInner, rounding * 0.55f);
    }

    const float faceWidth = faceBr.x - faceTl.x;
    const float faceHeight = faceBr.y - faceTl.y;
    if (faceWidth < 4.0f || faceHeight < 4.0f)
        return;

    dl->AddRectFilledMultiColor(faceTl, faceBr, colours.face, colours.face, colours.faceShade, colours.faceShade);

    // The window is wider than the circle that fits its height, so the arc is that circle
    // stretched across it.
    Dial dial;
    dial.pivot = ImVec2(faceTl.x + faceWidth * 0.5f, faceBr.y - ctx.s(2.5f));
    dial.radius = std::max(ctx.s(1.0f), faceHeight - ctx.s(5.5f));
    dial.stretch = std::max(ctx.s(1.0f), faceWidth * 0.44f) / dial.radius;
    dial.start = style.startAngle * kDegToRad;
    dial.end = style.endAngle * kDegToRad;
    const float radius = dial.radius;
    const float baseline = radius * 0.90f;
    const bool showLabels = !(br.x - tl.x < ctx.s(style.labelMinWidth));

    if (style.arc)
        strokeDialArc(dl, dial, baseline, 0.0f, 1.0f, withAlpha(colours.ink, 0.55f), ctx.s(0.9f));
    if (scale.red)
    {
        const float redStart = needleDeflection(scale, scale.redFrom);
        if (redStart < 0.999f)
            strokeDialArc(dl, dial, baseline, redStart, 1.0f, colours.accent, ctx.s(1.35f));
    }

    const float labelSize = std::min(std::max(radius * 0.16f, ctx.s(4.8f)), ctx.s(6.5f));
    for (int i = 0; i < scale.tickCount; ++i)
    {
        const NeedleTick& tick = scale.ticks[i];
        const float angle = dialAngle(dial, needleDeflection(scale, tick.value));
        const bool hot = scale.red && ((scale.maxValue >= scale.minValue) ? tick.value > scale.redFrom
                                                                         : tick.value < scale.redFrom);
        const ImU32 colour = hot ? colours.accent : colours.ink;

        dl->AddLine(dialPoint(dial, baseline, angle),
                    dialPoint(dial, baseline + ctx.s(tick.major ? 2.0f : 1.2f), angle), colour,
                    ctx.s(tick.major ? 0.85f : 0.55f));
        if (showLabels)
            centredText(dl, font, labelSize, dialPoint(dial, radius * 0.73f, angle), colour, tick.label);
    }

    if (showLabels)
    {
        for (int i = 0; i < scale.innerTickCount; ++i)
            centredText(dl, font, labelSize * 0.85f,
                        dialPoint(dial, radius * 0.55f, dialAngle(dial, scale.innerTicks[i].deflection)),
                        colours.innerInk, scale.innerTicks[i].label);
        centredText(dl, legendFont, labelSize + ctx.s(0.5f), ImVec2(dial.pivot.x, dial.pivot.y - radius * 0.42f),
                    colours.ink, style.legend);
        centredText(dl, legendFont, labelSize, ImVec2(dial.pivot.x, dial.pivot.y - radius * 0.42f + labelSize * 1.1f),
                    colours.innerInk, style.sublegend);
    }
    cornerMarks(ctx, font, labelSize + ctx.s(0.5f), faceTl, faceBr, style, colours, ctx.s(2.0f));

    if (style.hub == NeedleHub::chrome)
        chromeDome(ctx, dial.pivot, std::max(ctx.s(4.0f), radius * 0.10f));

    float lampRadius = 0.0f;
    const ImVec2 lamp = peakLampCentre(ctx, faceTl, faceBr, radius, lampRadius);
    if (style.peakLed)
        peakWell(ctx, lamp, lampRadius);

    if (style.glass)
        dl->AddRectFilledMultiColor(faceTl, ImVec2(faceBr.x, faceTl.y + faceHeight * 0.3f),
                                    IM_COL32(255, 255, 255, 30), IM_COL32(255, 255, 255, 30),
                                    IM_COL32(255, 255, 255, 0), IM_COL32(255, 255, 255, 0));

    const float tipRadius = radius * 0.95f;
    const float halfWidth = std::max(ctx.s(0.45f), radius * 0.015f);
    const ImVec2 shadowOffset(ctx.s(0.65f), ctx.s(0.5f));
    if (reading.hasSecond)
        drawBlade(dl, dial, dialAngle(dial, reading.second), tipRadius, halfWidth, colours.second, shadowOffset);
    drawBlade(dl, dial, dialAngle(dial, reading.deflection), tipRadius, halfWidth, colours.needle, shadowOffset);
    drawHub(ctx, style.hub, dial.pivot, radius, colours);

    if (style.peakLed && reading.peak)
        peakLight(ctx, lamp, lampRadius);
}

void needleMeter(const Context& ctx, const ImVec2 tl, const ImVec2 br, const float deflection,
                 const NeedleScale& scale, const NeedleMeterStyle& style)
{
    NeedleReading reading;
    reading.deflection = deflection;
    needleMeter(ctx, tl, br, reading, scale, style);
}

void needleMeter(const Context& ctx, const ImVec2 tl, const ImVec2 br, const NeedleReading& reading,
                 const NeedleScale& scale, const NeedleMeterStyle& style)
{
    NeedleColours colours;
    colours.face = style.face != 0 ? style.face : IM_COL32(0xf0, 0xe7, 0xcd, 0xff);
    colours.faceShade = style.faceShade != 0 ? style.faceShade : darker(colours.face, 0.12f);
    colours.ink = style.ink != 0 ? style.ink : IM_COL32(0x26, 0x20, 0x18, 0xff);
    colours.accent = style.accent != 0 ? style.accent : IM_COL32(0xc4, 0x2a, 0x22, 0xff);
    colours.needle = style.needle != 0 ? style.needle : colours.ink;
    colours.second = style.secondNeedle != 0 ? style.secondNeedle : IM_COL32(0x8a, 0x28, 0x28, 0xff);
    colours.innerInk = style.innerInk != 0 ? style.innerInk : withAlpha(colours.ink, 0.62f);
    colours.bezelInner = style.bezelInner != 0 ? style.bezelInner : brighter(style.bezel, 0.1f);

    ImFont* const font = style.font != nullptr ? style.font
                       : (ctx.fonts != nullptr && ctx.fonts->caption != nullptr ? ctx.fonts->caption
                                                                               : ImGui::GetFont());
    ImFont* const legendFont = style.legendFont != nullptr ? style.legendFont : font;

    switch (style.kind)
    {
    case NeedleFace::plain:
        plainNeedleMeter(ctx, tl, br, reading, scale, style, colours, font, legendFont);
        break;
    case NeedleFace::console:
        consoleNeedleMeter(ctx, tl, br, reading, scale, style, colours, font, legendFont);
        break;
    case NeedleFace::tapeMachine:
        tapeMachineNeedleMeter(ctx, tl, br, reading, scale, style, colours, font, legendFont);
        break;
    }
}

// --------------------------------------------------------------------------------------------------------------------

const FaderTick* decibelFaderTicks(int& count) noexcept
{
    static const FaderTick ticks[] = {
        { 6.0f, "+6" }, { 3.0f, "+3" }, { 0.0f, "0" }, { -3.0f, "3" }, { -6.0f, "6" },
        { -12.0f, "12" }, { -24.0f, "24" }, { -40.0f, "40" }, { -90.0f, "\xe2\x88\x9e" }
    };
    count = (int) (sizeof(ticks) / sizeof(ticks[0]));
    return ticks;
}

FaderResult fader(Context& ctx, const char* const id, const ImVec2 tl, const ImVec2 br,
                  const float value, const Range& range, const float defaultValue,
                  const FaderStyle& style)
{
    const Theme& theme = *ctx.theme;
    FaderResult result;
    result.value = value;

    const float inset = ctx.s(style.trackInset);
    const float trackTop = tl.y + inset;
    const float trackBottom = br.y - inset;
    const float trackHeight = std::max(1.0f, trackBottom - trackTop);
    const float centreX = (tl.x + br.x) * 0.5f;

    const ImGuiIO& io = ImGui::GetIO();
    DragState* const drag = ctx.drag;
    result.hovered = hitArea(ctx, id, tl, br);
    result.rightClicked = rightClickedOn(result.hovered);

    const bool reset = beginGesture(drag, value, range);
    const bool resetHeld = drag == nullptr && resetHeldWithoutDrag(reset);
    if (reset)
    {
        result.value = defaultValue;
        result.reset = true;
    }
    else if (continueGesture(drag))
    {
        const bool fine = fineDragHeld(io);
        if (fine && !drag->relative)
        {
            // From wherever the cap is now, so going fine part way does not jump it.
            drag->relative = true;
            drag->travel = clamp01(drag->travel);
        }

        if (drag->relative)
        {
            if (!ImGui::IsItemActivated() && differs(io.MouseDelta.y, 0.0f))
            {
                drag->travel -= io.MouseDelta.y / trackHeight * (fine ? 0.25f : 1.0f);
                drag->moved = true;
            }
        }
        else
        {
            drag->travel = clamp01((trackBottom - io.MousePos.y) / trackHeight);
            drag->moved = true;
        }

        if (drag->moved)
            result.value = range.snap(range.fromNorm(drag->travel));
        result.dragging = true;
    }
    else if (drag == nullptr && !resetHeld && ImGui::IsItemActive() && io.MouseDown[ImGuiMouseButton_Left])
    {
        // No DragState to hold a gesture in: the cap follows the pointer while it is held.
        result.value = range.snap(range.fromNorm(clamp01((trackBottom - io.MousePos.y) / trackHeight)));
        result.dragging = true;
    }
    result.changed = differs(result.value, value);

    const float position = trackBottom - trackHeight * range.toNorm(result.value);
    const float capWidth = std::min(br.x - tl.x - ctx.s(6.0f), ctx.s(style.capWidth));
    const float capHeight = ctx.s(style.capHeight);
    const float trackWidth = std::min(ctx.s(4.0f), (br.x - tl.x) * 0.18f);

    ctx.dl->AddRectFilled(ImVec2(centreX - trackWidth * 0.5f, trackTop),
                          ImVec2(centreX + trackWidth * 0.5f, trackBottom), theme.trackFill,
                          trackWidth * 0.5f);
    ctx.dl->AddRectFilledMultiColor(ImVec2(centreX - trackWidth * 0.5f, trackTop),
                                    ImVec2(centreX + trackWidth * 0.5f, trackTop + ctx.s(6.0f)),
                                    IM_COL32(0, 0, 0, 128), IM_COL32(0, 0, 0, 128),
                                    IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0));
    ctx.dl->AddRect(ImVec2(centreX - trackWidth * 0.5f, trackTop),
                    ImVec2(centreX + trackWidth * 0.5f, trackBottom), theme.trackBorder,
                    trackWidth * 0.5f, 0, ctx.s(0.6f));

    int tickCount = style.tickCount;
    const FaderTick* ticks = style.ticks;
    if (ticks == nullptr)
        ticks = decibelFaderTicks(tickCount);

    for (int i = 0; i < tickCount; ++i)
    {
        const float y = trackBottom - trackHeight * range.toNorm(ticks[i].value);
        const bool isZero = ! differs(ticks[i].value, 0.0f);
        const float leftOver = isZero ? ctx.s(4.0f) : ctx.s(3.0f);
        const float rightOver = isZero ? ctx.s(16.0f) : ctx.s(12.0f);

        ctx.dl->AddLine(ImVec2(centreX - trackWidth * 0.5f - leftOver, y),
                        ImVec2(centreX + trackWidth * 0.5f + rightOver, y),
                        IM_COL32(255, 255, 255, isZero ? 0x90 : 0x40),
                        isZero ? ctx.s(1.2f) : ctx.s(0.7f));

        if (!style.gutter || ticks[i].label == nullptr)
            continue;

        // The lowest tick is the infinity mark, which reads too small at the size the
        // numbers are set in.
        const bool isFloor = i == tickCount - 1;
        const float size = ctx.s(isFloor ? 16.0f : 10.5f);
        text(ctx, ctx.fonts->band, size,
             ImVec2(style.gutterLeft, y - size * (isFloor ? 0.75f : 0.55f)),
             centreX - capWidth * 0.5f - style.gutterLeft - ctx.s(3.0f),
             isZero ? theme.textBright : theme.tickLabel, ticks[i].label, Align::right);
    }

    const ImVec2 capTL(centreX - capWidth * 0.5f, position - capHeight * 0.5f);
    const ImVec2 capBR(centreX + capWidth * 0.5f, position + capHeight * 0.5f);

    ctx.dl->AddRectFilled(ImVec2(capTL.x - ctx.s(2.0f), capTL.y + ctx.s(2.0f)),
                          ImVec2(capBR.x + ctx.s(2.0f), capBR.y + ctx.s(4.0f)),
                          IM_COL32(0, 0, 0, 140), ctx.s(4.0f));

    const float bands[] = { 0.0f, 0.30f, 0.50f, 0.70f, 1.0f };
    const ImU32 stops[] = { theme.capTop, theme.capUpper, theme.capMid, theme.capUpper,
                            theme.capBottom };
    for (int i = 0; i < 4; ++i)
        ctx.dl->AddRectFilledMultiColor(ImVec2(capTL.x, capTL.y + capHeight * bands[i]),
                                        ImVec2(capBR.x, capTL.y + capHeight * bands[i + 1]),
                                        stops[i], stops[i], stops[i + 1], stops[i + 1]);

    ctx.dl->AddLine(ImVec2(capTL.x, capTL.y + ctx.s(1.0f)),
                    ImVec2(capBR.x, capTL.y + ctx.s(1.0f)), IM_COL32(255, 255, 255, 0x70),
                    ctx.s(1.0f));
    ctx.dl->AddLine(ImVec2(capTL.x, capBR.y - ctx.s(2.0f)),
                    ImVec2(capBR.x, capBR.y - ctx.s(2.0f)), IM_COL32(0, 0, 0, 0x40), ctx.s(1.0f));
    ctx.dl->AddRect(capTL, capBR, theme.capRim, ctx.s(2.5f), 0, ctx.s(1.0f));

    for (int i = -1; i <= 1; ++i)
    {
        const float y = position + ctx.s(4.0f) * (float) i;
        ctx.dl->AddRectFilled(ImVec2(capTL.x + ctx.s(3.0f), y),
                              ImVec2(capBR.x - ctx.s(3.0f), y + ctx.s(1.6f)), theme.capGroove);
        ctx.dl->AddLine(ImVec2(capTL.x + ctx.s(3.0f), y + ctx.s(2.4f)),
                        ImVec2(capBR.x - ctx.s(3.0f), y + ctx.s(2.4f)),
                        IM_COL32(255, 255, 255, 0x35), ctx.s(0.9f));
    }

    if (result.dragging && style.bubble && ctx.drag != nullptr)
    {
        if (style.valueText != nullptr)
            std::snprintf(ctx.drag->bubbleText, sizeof(ctx.drag->bubbleText), "%s",
                          style.valueText);
        else
            formatDecibels(ctx.drag->bubbleText, sizeof(ctx.drag->bubbleText), result.value);
        ctx.drag->bubbleAt = ImVec2(capBR.x, position);
    }

    return result;
}

// --------------------------------------------------------------------------------------------------------------------

TextFieldResult textField(Context& ctx, const char* const id, const ImVec2 tl, const ImVec2 br,
                          char* const buffer, const std::size_t bufferSize, const bool takeFocus)
{
    ++ctx.widgets;
    ctx.textFieldOpen = true;

    const Theme& theme = *ctx.theme;
    TextFieldResult result;

    ImGui::SetCursorScreenPos(tl);
    ImGui::PushItemWidth(br.x - tl.x);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImGui::ColorConvertU32ToFloat4(theme.fieldFill));
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(theme.fieldText));
    if (ctx.fonts->textEntry != nullptr)
        ImGui::PushFont(ctx.fonts->textEntry);

    if (takeFocus)
        ImGui::SetKeyboardFocusHere();

    const bool entered = ImGui::InputText(id, buffer, bufferSize,
                                          ImGuiInputTextFlags_EnterReturnsTrue
                                              | ImGuiInputTextFlags_AutoSelectAll);
    result.active = ImGui::IsItemActive();
    if (entered)
    {
        result.committed = true;
    }
    else if (ImGui::IsItemDeactivated())
    {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
            result.cancelled = true;
        else
            result.committed = true;
    }

    if (ctx.fonts->textEntry != nullptr)
        ImGui::PopFont();
    ImGui::PopStyleColor(2);
    ImGui::PopItemWidth();
    return result;
}

static void closeEntry(EntryState& entry) noexcept
{
    entry.editing = 0;
    entry.focus = false;
    entry.edited = false;
    entry.text[0] = 0;
}

ValueEntryResult valueEntry(Context& ctx, const char* const id, const ImVec2 tl, const ImVec2 br,
                            const float value, const char* const readout, const ValueCodec& codec,
                            const ValueEntryStyle& style)
{
    const Theme& theme = *ctx.theme;
    ValueEntryResult result;
    result.value = value;

    EntryState* const entry = codec.parse != nullptr ? ctx.entry : nullptr;
    const int frame = ImGui::GetFrameCount();

    ImGui::PushID(id);
    const ImGuiID fieldId = ImGui::GetID("##edit");

    if (entry != nullptr && entry->editing == fieldId)
    {
        // A field that went undrawn, under a page that turned while it was open, is
        // abandoned: left open, it would hold the view's keyboard with nothing showing.
        if (entry->lastFrame < frame - 1)
        {
            closeEntry(*entry);
            result.cancelled = true;
        }
        else
        {
            const TextFieldResult field = textField(ctx, "##edit", tl, br, entry->text,
                                                    sizeof(entry->text), entry->focus);
            result.hovered = ImGui::IsItemHovered();
            entry->edited = entry->edited || ImGui::IsItemEdited();
            entry->focus = false;
            entry->lastFrame = frame;
            result.editing = true;

            if (field.committed)
            {
                // Untouched, the field still holds the readout, which may be rounded for
                // display: parsing it would move the value with nothing typed. Emptied, it
                // holds no value, whatever a codec would make of an empty string.
                float parsed = value;
                if (entry->edited && entry->text[0] != 0 && codec.parse(entry->text, parsed, codec.user))
                {
                    result.value = parsed;
                    result.committed = true;
                    result.changed = differs(parsed, value);
                }
                closeEntry(*entry);
                result.editing = false;
            }
            else if (field.cancelled)
            {
                closeEntry(*entry);
                result.cancelled = true;
                result.editing = false;
            }

            ImGui::PopID();
            return result;
        }
    }

    char formatted[64];
    const char* shown = readout;
    if (shown == nullptr)
    {
        formatted[0] = 0;
        if (codec.format != nullptr)
            codec.format(value, formatted, sizeof(formatted), codec.user);
        shown = formatted;
    }

    ++ctx.widgets;
    // A readout the pointer is not over, that no press holds, cannot be clicked this frame:
    // it draws its text without asking Dear ImGui to track a button for it, which a view
    // with hundreds of readouts would otherwise pay for on every frame.
    bool clicked = false;
    const ImGuiID readoutId = ImGui::GetID("##readout");
    if (ImGui::IsMouseHoveringRect(tl, br, false) || ImGui::GetActiveID() == readoutId || nextItemPending())
    {
        ImGui::SetCursorScreenPos(tl);
        clicked = ImGui::InvisibleButton("##readout", ImVec2(std::max(1.0f, br.x - tl.x), std::max(1.0f, br.y - tl.y)));
        result.hovered = ImGui::IsItemHovered();
    }
    else
    {
        placeUnreached(readoutId, tl, br);
    }

    if (entry != nullptr && clicked)
    {
        entry->editing = fieldId;
        entry->focus = true;
        entry->edited = false;
        entry->lastFrame = frame;
        std::snprintf(entry->text, sizeof(entry->text), "%s", shown);
        result.editing = true;
    }

    if (entry != nullptr && result.hovered)
        ctx.dl->AddRectFilled(tl, br, IM_COL32(255, 255, 255, ImGui::IsItemActive() ? 30 : 16),
                              ctx.s(2.0f));

    ImFont* const font = style.font != nullptr ? style.font
                       : (ctx.fonts != nullptr && ctx.fonts->value != nullptr ? ctx.fonts->value
                                                                             : ImGui::GetFont());
    float size = ctx.s(style.fontSize);
    if (style.minFit < 1.0f)
    {
        const float natural = font->CalcTextSizeA(size, FLT_MAX, 0.0f, shown).x;
        const float room = br.x - tl.x;
        if (natural > room && natural > 0.0f)
            size *= std::max(style.minFit, room / natural);
    }
    text(ctx, font, size, ImVec2(tl.x, tl.y + (br.y - tl.y - size) * 0.5f), br.x - tl.x,
         style.colour != 0 ? style.colour : theme.textValue, shown, style.align);

    ImGui::PopID();
    return result;
}

// --------------------------------------------------------------------------------------------------------------------

void formatFrequency(char* const out, const std::size_t size, const float hz)
{
    if (hz >= 1000.0f)
    {
        const float k = hz / 1000.0f;
        if (k >= 10.0f)
            std::snprintf(out, size, "%.0fk", k);
        else
            std::snprintf(out, size, "%.1fk", k);
    }
    else
    {
        std::snprintf(out, size, "%.0f", hz);
    }
}

void formatGain(char* const out, const std::size_t size, const float db)
{
    if (std::fabs(db - std::round(db)) < 0.05f)
        std::snprintf(out, size, "%+.0f", db);
    else
        std::snprintf(out, size, "%+.1f", db);
}

void formatDecibels(char* const out, const std::size_t size, const float db,
                    const float minusInfinityAt)
{
    if (db <= minusInfinityAt)
        std::snprintf(out, size, "\xe2\x88\x9e");
    else
        std::snprintf(out, size, "%.1f", db);
}

} // namespace DuskWidgets
