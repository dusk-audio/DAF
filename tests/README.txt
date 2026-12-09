This directory contains several tests for DAF related things, from graphics to plugin stuff to utilities.
Each *.cpp file is meant to be its own test.

In order to test DAF components individually, some of these tests do not link against DGL but import/include its files.
All test files must be self-contained, in order to prevent surprises in regards global state and initialization stuff.

The following tests are present:

 - Application
 Verifies that creating an application instance and its event loop is working correctly.
 This test should automatically close itself without errors after a few seconds

 - Circle
 TODO

 - Color
 Runs a few unit-tests on top of the Color class. Mostly complete but still WIP.

 - Demo
 A full window with widgets to verify that contents are being drawn correctly, window can be resized and events work.
 Can be used in both Cairo and OpenGL modes, the Vulkan variant does not work right now.

 - DuskWidgets
 Drives the Dusk widget kit headless, with no window: ranges, knobs, faders, buttons and button banks, the click-to-type
 readout, module pills, needle meters and toggle plates, fed pointer and key events frame by frame and checked by what
 they return and draw.

 - Line
 TODO

 - NanoSubWidgets
 Verifies that NanoVG subwidgets are being drawn properly, and that hide/show calls work as intended.
 There should be a grey background with 3 squares on top, one of hiding every half second in a sequence.

 - Point
 Runs a few unit-tests on top of the Point class. Mostly complete but still WIP.

 - Rectangle
 TODO

 - Triangle
 TODO

 - Window
 Runs a few basic tests with Window showing, hiding and event loop.
 Will try to create a window on screen.
 Should automatically close after a few seconds.

Manual text-input checks (issue #128)

Build the DuskWidgets gallery with `make -C widgets/tests duskwidgets` on Linux
or macOS and run `widgets/tests/duskwidgets`. The CMake `daf-widgets-gallery` target can be
used on Windows. Double-click the name field beneath the MUTE and SOLO buttons.
For glyph rendering checks, build the text-entry font with a face that covers
the input language. A missing glyph does not change the UTF-8 text stored by
the field.

 - X11 with fcitx5 or IBus XIM: start the gallery in an X11 session with
   XMODIFIERS set for the running input method and a UTF-8 locale. Embedded
   editors use the host process's locale. Type a phonetic sequence and
   verify the XIM preview and candidate window follow the field's caret.
 - Wayland with fcitx5 or IBus: use a compositor that provides text-input-v3
   and has an input method configured. Repeat after changing output scale.
 - macOS Japanese input: switch to Hiragana, type nihon, then press Space to
   open the candidate chooser.
 - Windows Microsoft Japanese IME: select Hiragana and type nihon. Open the
   chooser and verify it opens beside the caret at 100% and scaled DPI.

For each platform, select a candidate and verify the full string appears once.
Start another composition, cancel it or focus a different field, and verify
the old preview clears and neither field gains the cancelled text. Switch to
direct keyboard input and verify ordinary typing and navigation still work.
