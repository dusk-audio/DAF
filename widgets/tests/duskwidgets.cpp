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

// Every widget in the Dusk set on one window: what they look like, how they behave, and
// a working example of the two calls the baked knob dome needs around atlas build time.

// ImGui is quite large, build it separately
#define IMGUI_SKIP_IMPLEMENTATION

#include "Application.hpp"
#ifdef DAF_WIDGETS_GALLERY_LINKED
#include "../imgui/DearImGui.hpp"
#else
#include "../imgui/DearImGui.cpp"
#endif
#include "../dusk/DuskWidgets.hpp"
#include "src/Resources.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

START_NAMESPACE_DGL

namespace dw = DuskWidgets;

// A band's frequency knob travels by its EQ core's anchors, evenly spaced along the
// travel however unevenly they are spaced in hertz. The Q table rises from broad to
// narrow while its knob turns from narrow to broad, so it is read from its far end.
static const float kFreqAnchors[] = { 30.0f, 40.0f, 50.0f, 60.0f, 80.0f, 100.0f,
                                      130.0f, 170.0f, 220.0f, 300.0f, 450.0f };
static const int kFreqAnchorCount = (int) (sizeof(kFreqAnchors) / sizeof(kFreqAnchors[0]));
static const float kQAnchors[] = { 0.4f, 0.5f, 0.7f, 1.0f, 1.4f, 2.0f, 2.8f, 4.0f };
static const int kQAnchorCount = (int) (sizeof(kQAnchors) / sizeof(kQAnchors[0]));

// The fader readout's codec: what a console accepts typed into it, "-INF" included.
static bool parseFaderText(const char* const text, float& value, void*)
{
    const char* p = text;
    while (*p == ' ' || *p == '+')
        ++p;
    if (std::strncmp(p, "-INF", 4) == 0 || std::strncmp(p, "-inf", 4) == 0)
    {
        value = -90.0f;
        return true;
    }
    char* end = nullptr;
    const float parsed = std::strtof(p, &end);
    if (end == p)
        return false;
    value = std::min(6.0f, std::max(-90.0f, parsed));
    return true;
}

static void formatFaderText(const float value, char* const out, const std::size_t size, void*)
{
    if (value <= -89.95f)
        std::snprintf(out, size, "-INF");
    else
        std::snprintf(out, size, "%.1f", (double) value);
}

class DuskWidgetsGallery : public ImGuiStandaloneWindow
{
public:
    DuskWidgetsGallery(Application& app)
        : ImGuiStandaloneWindow(app)
    {
        ImGuiIO& io(ImGui::GetIO());
        io.Fonts->Clear();
        fonts = dw::buildFonts(*io.Fonts, daf_resources::dejavusans_ttf,
                               (int)daf_resources::dejavusans_ttf_size, 1.0f);
        // Reserved before the atlas is packed, rasterised after: the dome is three
        // rectangles inside the font texture, so it costs no draw call of its own.
        knobs.reserve(*io.Fonts, 128);
        io.FontDefault = fonts.band;
        io.Fonts->Build();
        knobs.rasterise(*io.Fonts);

        // The stock broadcast face plus its percentage row, which is optional because a
        // gain-reduction face has no second row to print.
        vuScale = dw::broadcastVuScale();
        vuScale.innerTicks = dw::broadcastVuPercentTicks(vuScale.innerTickCount);
    }

protected:
    void onImGuiDisplay() override
    {
        const float width = getWidth();
        const float height = getHeight();

        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(width, height));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::PushStyleColor(ImGuiCol_WindowBg,
                              ImGui::ColorConvertU32ToFloat4(theme.background));
        ImGui::Begin("##gallery", nullptr,
                     ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize
                     | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar);

        dw::Context ctx;
        ctx.dl = ImGui::GetWindowDrawList();
        ctx.theme = &theme;
        ctx.fonts = &fonts;
        ctx.knobAtlas = &knobs;
        ctx.drag = &drag;
        ctx.entry = &entry;
        ctx.scale = 1.0f;

        char text[32];
        const ImU32 colours[] = { IM_COL32(0xc4, 0x44, 0x44, 0xff),
                                  IM_COL32(0x5f, 0xa5, 0x5f, 0xff),
                                  IM_COL32(0x58, 0x78, 0xb0, 0xff),
                                  IM_COL32(0xd0, 0x90, 0x60, 0xff),
                                  IM_COL32(0xe0, 0xe0, 0xe4, 0xff) };
        const char* const captions[] = { "GAIN", "FREQ", "Q", "DRIVE", "MIX" };

        dw::text(ctx, fonts.title, 13.0f, ImVec2(20, 14), 200, theme.textBright,
                 "Dusk widgets", dw::Align::left);

        for (int i = 0; i < 5; ++i)
        {
            char id[8];
            std::snprintf(id, sizeof id, "##k%d", i);
            std::snprintf(text, sizeof text, "%+.1f", knobValues[i]);

            dw::KnobStyle style;
            style.fill = colours[i];
            style.caption = captions[i];
            style.value = text;

            const auto result = dw::knob(ctx, id, ImVec2(46.0f + i * 66.0f, 74.0f), 16.0f,
                                         knobValues[i], gainRange, 0.0f, style);
            if (result.changed)
                knobValues[i] = result.value;
            if (result.reset)
                std::snprintf(status, sizeof status, "%s reset to its default", captions[i]);
            if (result.rightClicked)
            {
                learnKnob = i;
                ImGui::OpenPopup("##learn");
            }
        }

        // A right-click hands the host its menu, MIDI learn and the like.
        if (ImGui::BeginPopup("##learn"))
        {
            if (ImGui::MenuItem("MIDI learn"))
                std::snprintf(status, sizeof status, "learning %s", captions[learnKnob]);
            if (ImGui::MenuItem("Reset"))
                knobValues[learnKnob] = 0.0f;
            ImGui::EndPopup();
        }

        const bool engaged = compEngaged;
        const auto pill = dw::modulePill(ctx, "##pill", ImVec2(20, 118), ImVec2(200, 138),
                                         "COMP", engaged, colours[3]);
        if (pill.toggled)
            compEngaged = !engaged;
        if (pill.labelClicked)
            ImGui::OpenPopup("##pillMenu");
        if (ImGui::BeginPopup("##pillMenu"))
        {
            ImGui::MenuItem("Opto");
            ImGui::MenuItem("FET");
            ImGui::EndPopup();
        }

        dw::ButtonStyle button;
        button.onFill = IM_COL32(0xff, 0x45, 0x00, 0xff);
        button.fontSize = 11.0f;
        if (dw::textButton(ctx, "##mute", ImVec2(20, 146), ImVec2(78, 168), "MUTE", muted,
                           button)
                .clicked)
            muted = !muted;

        button.onFill = IM_COL32(0xcc, 0xcc, 0x00, 0xff);
        if (dw::textButton(ctx, "##solo", ImVec2(84, 146), ImVec2(142, 168), "SOLO", soloed,
                           button)
                .clicked)
            soloed = !soloed;

        if (editingName)
        {
            const auto field = dw::textField(ctx, "##name", ImVec2(20, 176), ImVec2(200, 198),
                                             name, sizeof name, takeFocus);
            takeFocus = false;
            if (field.committed || field.cancelled)
                editingName = false;
        }
        else
        {
            if (dw::hitArea(ctx, "##nameLabel", ImVec2(20, 176), ImVec2(200, 198))
                && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            {
                editingName = true;
                takeFocus = true;
            }
            dw::text(ctx, fonts.title, 13.0f, ImVec2(20, 180), 180, theme.textValue, name,
                     dw::Align::left);
        }

        dw::text(ctx, fonts.caption, 8.0f, ImVec2(20, 206), 180, theme.textDim,
                 "double-click the name to rename, the knobs to reset", dw::Align::left);
        dw::text(ctx, fonts.caption, 8.0f, ImVec2(20, 216), 180, theme.textDim,
                 "alt-click resets, shift or ctrl drags fine", dw::Align::left);

        // A moving programme signal, so the meter and the gain reduction column show
        // their ballistics rather than a still frame.
        phase += ImGui::GetIO().DeltaTime * 1.7f;
        const float beat = std::fmod(phase, 1.0f);
        const float level = -48.0f + 46.0f * std::exp(-beat * 5.0f);
        meterBallistics.tick(level, 2.0f);

        const float top = 240.0f;
        const float bottom = std::max(top + 80.0f, height - 44.0f);

        dw::FaderStyle faderStyle;
        faderStyle.gutterLeft = 20.0f;
        const auto moved = dw::fader(ctx, "##fader", ImVec2(66, top), ImVec2(106, bottom),
                                     faderDb, faderRange, 0.0f, faderStyle);
        if (moved.changed)
            faderDb = moved.value;

        // The readout under the fader takes a typed level: Enter keeps it, Escape does not.
        char readout[16];
        formatFaderText(faderDb, readout, sizeof readout, nullptr);
        dw::ValueCodec codec;
        codec.parse = parseFaderText;
        const auto typed = dw::valueEntry(ctx, "##faderValue", ImVec2(56, bottom + 6.0f),
                                          ImVec2(116, bottom + 24.0f), faderDb, readout, codec);
        if (typed.changed)
            faderDb = typed.value;

        dw::meter(ctx, ImVec2(112, top + 18.0f), ImVec2(126, bottom - 18.0f),
                  meterBallistics.displayed, meterBallistics.peakHold);

        dw::GainReductionStyle grStyle;
        grStyle.handle = true;
        const auto gr = dw::gainReduction(ctx, "##gr", ImVec2(130, top + 18.0f),
                                          ImVec2(154, bottom - 18.0f),
                                          std::min(0.0f, threshold - meterBallistics.displayed),
                                          threshold, grStyle);
        if (gr.changed)
            threshold = gr.threshold;

        // The needle meters, driven from the same programme signal, with the scale as data:
        // the same widget is a broadcast VU or a gain-reduction meter depending only on
        // which NeedleScale it is handed.
        vuNeedle.tick(dw::needleDeflection(vuScale, meterBallistics.displayed + 2.0f),
                      ImGui::GetIO().DeltaTime);
        grNeedle.tick(dw::needleDeflection(dw::gainReductionScale(),
                                           std::max(0.0f, meterBallistics.displayed - threshold)),
                      ImGui::GetIO().DeltaTime);

        const float rightLeft = 180.0f;
        const float rightRight = std::max(rightLeft + 120.0f, std::min(500.0f, width - 20.0f));

        dw::NeedleMeterStyle vuStyle;
        vuStyle.bezel = IM_COL32(0xa8, 0x8c, 0x60, 0xff);
        vuStyle.legend = "VU";
        vuStyle.sublegend = "L";
        vuStyle.leftMark = "-";
        vuStyle.rightMark = "+";
        dw::needleMeter(ctx, ImVec2(rightLeft, top), ImVec2(rightRight, top + 140.0f),
                        vuNeedle.deflection, vuScale, vuStyle);

        dw::NeedleMeterStyle grStyle2;
        grStyle2.bezel = IM_COL32(0x4b, 0x4f, 0x50, 0xff);
        grStyle2.face = IM_COL32(0xf3, 0xd6, 0x8d, 0xff);
        grStyle2.ink = IM_COL32(0x5e, 0x40, 0x22, 0xff);
        grStyle2.legend = "VU";
        grStyle2.sublegend = "GAIN REDUCTION";
        dw::needleMeter(ctx, ImVec2(rightLeft, top + 150.0f),
                        ImVec2(rightRight, top + 290.0f), grNeedle.deflection,
                        dw::gainReductionScale(), grStyle2);

        // A latching bank in each orientation and each active style, including the
        // visual-order remap a printed ratio column needs.
        static const char* const ratios[] = { "4", "8", "12", "20", "ALL" };
        static const int ratioOrder[] = { 3, 2, 1, 0, 4 };

        dw::ButtonBankStyle bank;
        bank.captionText = "RATIO";
        bank.order = ratioOrder;
        const auto ratio = dw::buttonBank(ctx, "##ratio", ImVec2(rightLeft, top + 330.0f),
                                          ImVec2(rightLeft + 58.0f, top + 460.0f), ratios, 5,
                                          ratioIndex, bank);
        if (ratio.changed)
            ratioIndex = ratio.clicked;

        dw::ButtonBankStyle meterBank;
        meterBank.orientation = dw::BankOrientation::horizontal;
        meterBank.labelSide = dw::BankLabelSide::inside;
        meterBank.activeStyle = dw::BankActiveStyle::pressed;
        meterBank.captionText = "METER";
        meterBank.face = IM_COL32(0x9a, 0x9a, 0x9e, 0xff);
        meterBank.label = IM_COL32(0x2a, 0x2a, 0x2e, 0xff);
        meterBank.labelActive = IM_COL32(0x10, 0x10, 0x12, 0xff);
        static const char* const meterModes[] = { "GR", "+8", "+4", "OFF" };
        const auto mode = dw::buttonBank(ctx, "##metermode",
                                         ImVec2(rightLeft + 78.0f, top + 340.0f),
                                         ImVec2(rightRight, top + 372.0f), meterModes, 4,
                                         meterMode, meterBank);
        if (mode.changed)
            meterMode = mode.clicked;

        drawConsoleColumn(ctx, 520.0f, height);

        dw::drawDragBubble(ctx);

        std::snprintf(text, sizeof text, "%d widgets   %d verts", ctx.widgets,
                      ctx.dl->VtxBuffer.Size);
        dw::text(ctx, fonts.value, 11.0f, ImVec2(width - 180.0f, 16.0f), 160, theme.textDim,
                 text, dw::Align::right);

        ImGui::End();
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
    }

private:
    // What a console strip adds to the set: its two VU faces, a section whose header sits
    // inside its box, latching switch caps, stepped and anchored knobs, and module pills
    // that leave room for a meter.
    void drawConsoleColumn(dw::Context& ctx, const float left, const float height)
    {
        const float dt = ImGui::GetIO().DeltaTime;
        const ImU32 gold = IM_COL32(0xd0, 0x90, 0x60, 0xff);

        // A needle per channel, from the programme signal at a VU reference, and the PEAK
        // lamp held for 600 ms after +4.
        const float vuLeft = meterBallistics.displayed + 16.0f;
        const float vuRight = meterBallistics.displayed + 13.0f;
        consoleLeft.tick(dw::needleDeflection(dw::consoleVuScale(), vuLeft), dt);
        consoleRight.tick(dw::needleDeflection(dw::consoleVuScale(), vuRight), dt);
        tapeLeft.tick(dw::needleDeflection(dw::tapeMachineVuScale(), vuLeft - 3.0f), dt);
        tapeRight.tick(dw::needleDeflection(dw::tapeMachineVuScale(), vuRight - 3.0f), dt);
        peakHold = std::max(vuLeft, vuRight) >= 4.0f ? 0.6f : std::max(0.0f, peakHold - dt);

        dw::NeedleReading stereo;
        stereo.deflection = consoleLeft.deflection;
        stereo.second = consoleRight.deflection;
        stereo.hasSecond = true;
        stereo.peak = peakHold > 0.0f;
        // At the sizes a bus or master strip gives it: 164 x 90, and 76 tall when compact.
        const dw::NeedleMeterStyle console = dw::consoleVuStyle();
        dw::needleMeter(ctx, ImVec2(left, 40.0f), ImVec2(left + 164.0f, 130.0f), stereo,
                        dw::consoleVuScale(), console);
        // The same face too narrow for its numbers keeps its ticks and drops the rest.
        dw::needleMeter(ctx, ImVec2(left + 174.0f, 40.0f), ImVec2(left + 254.0f, 116.0f), stereo,
                        dw::consoleVuScale(), console);

        // The tape module's record meters, one per channel.
        const dw::NeedleMeterStyle tape = dw::tapeMachineVuStyle();
        dw::needleMeter(ctx, ImVec2(left, 140.0f), ImVec2(left + 75.0f, 177.0f), tapeLeft.deflection,
                        dw::tapeMachineVuScale(), tape);
        dw::needleMeter(ctx, ImVec2(left + 81.0f, 140.0f), ImVec2(left + 156.0f, 177.0f), tapeRight.deflection,
                        dw::tapeMachineVuScale(), tape);

        // A section in a box of its own: its header draws no pill, so it reads as part of
        // the section rather than as a box in a box.
        const ImVec2 boxTl(left, 190.0f);
        const ImVec2 boxBr(left + 310.0f, 310.0f);
        dw::panel(ctx, boxTl, boxBr, theme.panelFill, theme.panelBorder, 1.0f, 4.0f, 1.0f);
        dw::PillStyle bare;
        bare.framed = false;
        const auto header = dw::modulePill(ctx, "##eqHeader", ImVec2(boxTl.x + 4.0f, boxTl.y + 4.0f),
                                           ImVec2(boxBr.x - 4.0f, boxTl.y + 24.0f), "EQ", eqEngaged, 0, bare);
        if (header.toggled)
            eqEngaged = !eqEngaged;
        if (header.rightClicked)
            ImGui::OpenPopup("##eqMenu");
        if (ImGui::BeginPopup("##eqMenu"))
        {
            if (ImGui::MenuItem("Reset EQ"))
            {
                lfStep = 1.0f;
                eqFreq = 100.0f;
                eqQ = 1.0f;
            }
            ImGui::EndPopup();
        }

        // Latching switch caps: raised when out, recessed and lit when in.
        if (dw::togglePlate(ctx, "##hp", ImVec2(boxTl.x + 12.0f, boxTl.y + 40.0f),
                            ImVec2(boxTl.x + 48.0f, boxTl.y + 61.0f), "HP", hpOn).clicked)
            hpOn = !hpOn;
        if (dw::togglePlate(ctx, "##lp", ImVec2(boxTl.x + 12.0f, boxTl.y + 70.0f),
                            ImVec2(boxTl.x + 48.0f, boxTl.y + 91.0f), "LP", lpOn).clicked)
            lpOn = !lpOn;

        // A stepped knob, and two that travel by a table of anchors: a frequency, and a Q
        // whose table is read from its far end.
        static const char* const lfSteps[] = { "20", "30", "60", "100" };
        dw::KnobStyle style;
        style.fill = gold;
        style.caption = "LF";
        style.value = lfSteps[std::min(3, std::max(0, (int) lfStep))];
        const auto stepped = dw::knob(ctx, "##lfStep", ImVec2(boxTl.x + 100.0f, boxTl.y + 66.0f), 16.0f,
                                      lfStep, dw::Range(0.0f, 3.0f).withInterval(1.0f), 1.0f, style);
        if (stepped.changed)
            lfStep = stepped.value;

        char text[16];
        dw::formatFrequency(text, sizeof text, eqFreq);
        style.fill = IM_COL32(0x58, 0x78, 0xb0, 0xff);
        style.caption = "FREQ";
        style.value = text;
        const auto freq = dw::knob(ctx, "##eqFreq", ImVec2(boxTl.x + 170.0f, boxTl.y + 66.0f), 16.0f, eqFreq,
                                   dw::Range::withAnchors(kFreqAnchors, kFreqAnchorCount).withInterval(1.0f),
                                   100.0f, style);
        if (freq.changed)
            eqFreq = freq.value;

        char qText[16];
        std::snprintf(qText, sizeof qText, "%.2f", (double) eqQ);
        style.fill = IM_COL32(0xe0, 0xe0, 0xe4, 0xff);
        style.caption = "Q";
        style.value = qText;
        const auto q = dw::knob(ctx, "##eqQ", ImVec2(boxTl.x + 240.0f, boxTl.y + 66.0f), 16.0f, eqQ,
                                dw::Range::withAnchors(kQAnchors, kQAnchorCount, true).withInterval(0.01f), 1.0f,
                                style);
        if (q.changed)
            eqQ = q.value;

        // Module pills with room for a small meter, which the host draws: inline, and
        // stacked under the header of a pill too narrow for one row.
        const float reduction = std::max(0.0f, meterBallistics.displayed - threshold);
        dw::PillStyle inlineMeter;
        inlineMeter.meter = dw::PillMeter::right;
        const auto comp = dw::modulePill(ctx, "##compMeter", ImVec2(left, 326.0f), ImVec2(left + 180.0f, 348.0f),
                                         "COMP", compEngaged, 0, inlineMeter);
        if (comp.toggled)
            compEngaged = !compEngaged;
        drawMiniMeter(ctx, comp.meterTl, comp.meterBr, compEngaged ? reduction : 0.0f);

        dw::PillStyle stacked;
        stacked.meter = dw::PillMeter::below;
        const auto narrow = dw::modulePill(ctx, "##compStacked", ImVec2(left + 192.0f, 320.0f),
                                           ImVec2(left + 238.0f, 358.0f), "COMP", compEngaged, 0, stacked);
        if (narrow.toggled)
            compEngaged = !compEngaged;
        drawMiniMeter(ctx, narrow.meterTl, narrow.meterBr, compEngaged ? reduction : 0.0f);

        dw::text(ctx, fonts.caption, 8.0f, ImVec2(left, 370.0f), 310.0f, theme.textDim,
                 "right-click a top-row knob or the EQ header for its menu; click the fader readout to type",
                 dw::Align::left);
        dw::text(ctx, fonts.label, 9.0f, ImVec2(left, height - 24.0f), 310.0f, theme.textValue, status,
                 dw::Align::left);
    }

    // A gain-reduction bar for a pill's meter slot, the way a host might draw one.
    void drawMiniMeter(const dw::Context& ctx, const ImVec2 tl, const ImVec2 br, const float reductionDb) const
    {
        if (br.x - tl.x < 6.0f || br.y - tl.y < 4.0f)
            return;
        ctx.dl->AddRectFilled(tl, br, IM_COL32(0x1a, 0x20, 0x1a, 0xff), 1.6f);
        ctx.dl->AddRect(tl, br, IM_COL32(0x6a, 0x75, 0x67, 0xff), 1.6f, 0, 0.7f);
        const float fill = std::min(1.0f, reductionDb / 20.0f);
        if (fill > 0.0f)
            ctx.dl->AddRectFilled(ImVec2(tl.x + 2.0f, tl.y + 2.0f),
                                  ImVec2(tl.x + 2.0f + (br.x - tl.x - 4.0f) * fill, br.y - 2.0f),
                                  IM_COL32(0xef, 0xc5, 0x74, 0xff));
    }

    dw::Theme theme;
    dw::Fonts fonts;
    dw::KnobAtlas knobs;
    dw::DragState drag;
    dw::EntryState entry;
    dw::NeedleBallistics consoleLeft;
    dw::NeedleBallistics consoleRight;
    dw::NeedleBallistics tapeLeft;
    dw::NeedleBallistics tapeRight;
    float peakHold = 0.0f;
    float lfStep = 1.0f;
    float eqFreq = 100.0f;
    float eqQ = 1.0f;
    int learnKnob = 0;
    char status[64] = "";
    bool eqEngaged = true;
    bool hpOn = false;
    bool lpOn = true;
    dw::MeterBallistics meterBallistics;
    dw::NeedleBallistics vuNeedle;
    dw::NeedleBallistics grNeedle;
    dw::NeedleScale vuScale;
    dw::Range gainRange { -15.0f, 15.0f, 1.0f };
    dw::Range faderRange = dw::Range::withMidPoint(-90.0f, 6.0f, -12.0f).withInterval(0.1f);

    float knobValues[5] = { 2.5f, -1.5f, 0.0f, 6.0f, -3.0f };
    float faderDb = 0.0f;
    float threshold = -14.0f;
    float phase = 0.0f;
    int ratioIndex = 1;
    int meterMode = 0;
    char name[64] = "KICK IN";
    bool compEngaged = true;
    bool muted = false;
    bool soloed = false;
    bool editingName = false;
    bool takeFocus = false;
};

END_NAMESPACE_DGL

int main(int, char**)
{
    USE_NAMESPACE_DGL;

    Application app;
    DuskWidgetsGallery win(app);
    win.setGeometryConstraints(860, 720, false);
    win.setSize(880, 800);
    win.setResizable(true);
    win.setTitle("Dusk widgets");
    win.show();
    app.exec();

    return 0;
}
