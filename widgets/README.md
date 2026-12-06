# DAF Widgets
## Reusable GUI widgets for [DAF](https://github.com/dusk-audio/DAF), the Dusk Audio Framework

**This is a fork of [DISTRHO/DPF-Widgets](https://github.com/DISTRHO/DPF-Widgets) by Filipe Coelho
and contributors.** Most of the code here is theirs and it is very good. The fork exists so that
[Dusk Audio](https://github.com/dusk-audio) builds pin one tree they control alongside
[DAF](https://github.com/dusk-audio/DAF). If you are building on DPF, use DISTRHO's original.

On top of upstream this tree carries an MSVC compatibility fix, a handful of Dear ImGui
integration fixes (telling ImGui when the window focus changes, releasing the graphics context in
the standalone constructor, keeping non-finite values out of the draw list, and clearing key state
on focus loss without cancelling a drag in progress), and one widget set of its own,
`dusk/DuskWidgets`, described under Status below.

Renamed from DPF-Widgets to DAF-Widgets in August 2026 so that two identically named repositories
stop sending people and tooling to the wrong tree. The name marks whose checkout this is, not
whose work it is. Original copyright notices and licence terms are retained in every file.

Development here is one-way in both directions: nothing is submitted to DISTRHO, and no DISTRHO
commit is merged back in. Report bugs on the
[dusk-audio/DAF issue tracker](https://github.com/dusk-audio/DAF/issues).

The widget kit is vendored inside DAF under `widgets/`.

#### generic / ResizeHandle

Resize handle for DAF windows, will sit on bottom-right.

Works in both Cairo and OpenGL modes (classic/legacy OpenGL only, does not support OpenGL3 mode).

Used very often and in many plugins.


#### imgui / DearImGui

![screenshot](https://raw.githubusercontent.com/DISTRHO/dear-plugins/main/plugins/ImGuiDemo/Screenshot.png)

Exposes the [Dear ImGui](https://github.com/ocornut/imgui/) drawing API inside a DGL Widget.
The drawing function `onDisplay()` is implemented internally but a new `onImGuiDisplay()` needs to be overridden instead.
This class will take care of setting up ImGui for drawing, and also also user input, resizes and everything in between.

Used in:

- [dear-plugins](https://github.com/DISTRHO/dear-plugins)
- [Ildaeil](https://github.com/DISTRHO/Ildaeil)
- [master_me](https://github.com/trummerschlunk/master_me/) (histogram display)
- [WSTD CRSHR](https://github.com/Wasted-Audio/wstd-crshr)
- [WSTD DLAY](https://github.com/Wasted-Audio/wstd-dlay)
- [WSTD DL3Y](https://github.com/Wasted-Audio/wstd-dl3y)
- [WSTD EQ](https://github.com/Wasted-Audio/wstd-eq)
- [WSTD 3Q](https://github.com/Wasted-Audio/wstd-3q)
- [WSTD FLANGR](https://github.com/Wasted-Audio/wstd-flangr)
- [WSTD FL3NGR](https://github.com/Wasted-Audio/wstd-fl3ngr)
- [WSTD FLDR](https://github.com/Wasted-Audio/wstd-fldr)
- [WSTD MANGLR](https://github.com/Wasted-Audio/wstd-manglr)
- [WSTD M3NGLR](https://github.com/Wasted-Audio/wstd-m3nglr)
- [WSTD SMTHR](https://github.com/Wasted-Audio/wstd-smthr)

See [imgui-template-plugin](https://github.com/DISTRHO/imgui-template-plugin/) for a CMake-based template plugin project around ImGui.
See [imgui-template-app](https://github.com/DISTRHO/imgui-template-app/) for a standalone application template.


#### dusk / DuskWidgets

![screenshot](screenshots/DuskWidgets.png)

The mixing-console widget set shared by Dusk Studio and the Dusk plug-in UIs: the knob with its
pre-rendered dome, the full-travel fader, the segmented meter, the gain-reduction column, the
analogue needle meter, the latching button bank, the module header pill, buttons, the toggle
plate, the drag value bubble, the text field and the click-to-type readout, plus the theme, the
font baking and the shared value formatting.

The set is a namespace of free functions taking
an `ImDrawList` and a `Context`, not a `SubWidget` subclass, so that a host which already has a Dear
ImGui context can draw with it whatever windowing it runs on: Dusk Studio uses it outside DGL
entirely. It depends on Dear ImGui only.

**`widgets/dusk/DuskWidgets.cpp` has to be compiled**, alongside `widgets/imgui/DearImGui.cpp`. Including the
header alone links only for the parts that are inline, which is none of the widgets. A CMake
consumer adds it to the same source list its ImGui backend is in; the gallery under `tests/` is a
worked example of the whole set, including the two calls the baked knob dome needs around
`ImFontAtlas::Build()`.

Values go in and come back out: a widget never writes through a pointer, so the caller decides
whether a parameter lives in an atomic, in a host parameter or in a plain float.

What the set does, beyond drawing:

- **Ranges.** A `Range` is skewed the way a JUCE `NormalisableRange` is, or travels by a table of
  anchors (`Range::withAnchors()`): anchor *i* is the value at travel *i* / (count - 1), linear in
  between, read from either end, so a knob can follow the positions its DSP core prints. An
  interval (`withInterval()`) makes it stepped; the knob and the fader snap what they produce,
  and `snap()` lands a decimal step such as 0.1 on the float a typed value gives. A value past
  the last step inside the range rests on that step, so the upper end is on the grid only when
  the interval divides the span.
- **Knobs and faders.** Shift, Ctrl or Cmd drags fine, at a quarter of the rate. Pressing or
  letting go of the modifier part way changes the rate without moving the value. On macOS Dear
  ImGui turns a Ctrl+click into a right-click, so a one-button trackpad reaches the menu and a
  drag there goes fine with Shift or Cmd. A double-click, or a click with Alt alone, puts the
  value back to its default and sets the result's `reset`, so a caller can treat a reset apart
  from a turn. A right-click comes back as `rightClicked` for the host's menu, MIDI learn for
  one. A knob click that does not move changes nothing. Each wheel notch moves a stepped knob at
  least one step, and a notch while the knob is held moves the drag with it. A fader press puts
  the cap under the pointer; with a fine modifier held the cap stays put and follows the
  pointer's movement. Without a `DragState` in `Context::drag`, a fader only follows the pointer
  and a knob only takes the wheel and the reset.
- **Clicks.** A click or a right-click on any control is pressed and let go on that control, so
  a press that began on a knob or a fader and was let go over a button, a plate or a pill is
  not that control's click. A drag whose control stops being drawn while it is held ends when
  Dear ImGui lets go of it, in `drawDragBubble()`, so a view that redraws during a drag goes
  idle again.
- **Click-to-type readouts.** `valueEntry()` shows a readout that opens a text field when
  clicked. A `ValueCodec` the caller supplies parses what is typed, and Enter commits it,
  Escape cancels and text that does not parse changes nothing. A field closed with nothing
  typed in it commits nothing, so a readout rounded for display does not round the value. One
  `EntryState` per view, handed over in `Context::entry`, holds the field being edited.
- **Module pills.** `PillStyle` draws a header with no pill of its own, for a header inside its
  section's box, and leaves a slot for a small meter, beside the label or under a header row,
  which the caller draws into. A label wider than the room the slot leaves is set smaller and
  clipped, and left out when there is no room. A right-click on the pill is reported, and an
  accent of 0 lights the LED in `Theme::lampOn`.
- **Needle meters.** A `NeedleReading` carries one needle or a stereo pair, and lights the PEAK
  lamp. A `NeedleMeterStyle` picks the face (`plain`, `console`, `tapeMachine`) and the hub (a
  mound, a chrome dome and cap, or a pin), and drops the numbers and captions on a meter narrower
  than `labelMinWidth`. A console face too small for its dial draws its housing and face alone.
  `consoleVuScale()` with `consoleVuStyle()` is the console's warm-cream VU, and
  `tapeMachineVuScale()` with `tapeMachineVuStyle()` is Tape Machine 2's meter.
- **Toggle plates.** `togglePlate()` is a latching switch cap: raised when off, recessed and lit
  when on, in `Theme::lampOn` (0x60d060), the one colour every lamp or switch meaning "in" uses.
  A plate too small to draw takes no clicks either.

`tests/DuskWidgets.cpp` drives all of this headless, with pointer and key events, as one of the
unit tests `make -C tests run` runs.

Being adopted by Dusk Studio and the Dusk plug-in fleet, which reached the same widgets
independently and are converging on this copy.


Widgets use one header and an optional implementation file, live in `DGL_NAMESPACE`
(the ImGui-only Dusk kit uses its own namespace), work across platforms, and use
an ISC-compatible licence.
