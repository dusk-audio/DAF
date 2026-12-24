Taken from https://github.com/ocornut/imgui master branch with tagged release 1.91.1b

DAF carries local changes for the OpenGL backends (see dpf-changes.diff), text input
preedit and mouse timing. Rebuild users of imgui_internal.h with the same headers.

DGL passes button timestamps to ImGuiIO::AddMouseButtonEventWithTime in milliseconds.
Use this entry point if a backend can queue several clicks before the next frame.
If either press lacks a timestamp (AddMouseButtonEvent or a zero timestamp), ImGui
uses the time of the first NewFrame that sees each press. Clicks queued together
then have no measurable gap, even when ImGui processes them on different frames.
