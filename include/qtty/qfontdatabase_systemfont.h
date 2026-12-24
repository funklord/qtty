// qtty/qfontdatabase_systemfont.h -- makes QFontDatabase::systemFont() give the
// terminal's own font to a program that asks for the fixed one.
//
// An editor that draws its own text asks for it, and lays its lines and places
// its caret by it. Qt 5 has no fixed font on this platform and answers with a
// proportional one, in which openscad's editor lost the spaces between words;
// Qt 6 has one, narrower than a cell.
//
// Include it in ONE source file of the program and nowhere else, as
// qtty/qdrag_exec.h is and for its reasons, which that file gives: it DEFINES A
// FUNCTION OF QT'S, and has no effect where Qt is linked statically or the
// program is itself loaded as a library. Qtty::fixed_font() is the call to make
// there. In a GUI run it is Qt's own.
#pragma once
#include <QFontDatabase>
#include <dlfcn.h>
#include "qtty/application.h"

QFont QFontDatabase::systemFont(QFontDatabase::SystemFont type) {
	static auto *const qt = reinterpret_cast<QFont (*)(SystemFont)>(
	    dlsym(RTLD_NEXT, "_ZN13QFontDatabase10systemFontENS_10SystemFontE"));
	const QFont font = qt ? qt(type) : QFont();
	return type == FixedFont ? Qtty::fixed_font(font) : font;
}
