// terminal_font.h -- what the terminal's font can be trusted to draw.
#pragma once

#include <QByteArray>

namespace Qtty {

// From TERM, as the rest of qtty decides it (the Linux console's plain dots
// in ansi_backend.cpp). Not the locale: every other widget is drawn in UTF-8
// whatever LANG says, and one drawing downgrading alone would be the only
// thing on the screen that did.
struct TerminalFont {
	bool console = false;   // cp437's blocks and shades; no quadrants, no braille
	bool ascii = false;     // nothing past ASCII
};

inline TerminalFont terminal_font() {
	const QByteArray term = qgetenv("TERM");
	TerminalFont f;
	f.console = term == "linux";
	f.ascii = term == "dumb" || term == "ansi" || term.startsWith("vt");
	return f;
}

} // namespace Qtty
