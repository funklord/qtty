// src/runtime/frame_request.h -- ask for a frame from where no widget is.
//
// INTERNAL. What an Overlay or the theme changes is on the screen and belongs
// to no widget, so no event says it changed. The idle tick found it within a
// tenth of a second while it ran ten times a second; it backs off now
// (project.md 8.826), so these say so themselves.
#pragma once

namespace Qtty {

// Every live scheduler draws a frame soon. Nothing where none is running, so
// a setter calls it without asking.
void request_frames();

} // namespace Qtty
