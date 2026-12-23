// qtty/qpainter_drawglyphrun.h -- makes QPainter::drawGlyphRun() write text.
//
// Include it in ONE source file of the program and nowhere else, as
// qtty/qdrag_exec.h is and for its reasons, which that file gives: it DEFINES
// A FUNCTION OF QT'S, and has no effect where Qt is linked statically or the
// program is itself loaded as a library. Qtty::draw_glyph_run() is the call to
// make there.
//
// A glyph run names shapes in a face and no letters, and Qt hands a paint
// engine a text item with neither, so nothing at all was drawn. Anything not
// painted into cells is Qt's own.
#pragma once
#include <QGlyphRun>
#include <QPainter>
#include <dlfcn.h>
#include "qtty/paint.h"

void QPainter::drawGlyphRun(const QPointF &position, const QGlyphRun &run) {
	if (Qtty::draw_glyph_run(*this, position, run)) return;
	static auto *const qt = reinterpret_cast<
	    void (*)(QPainter *, const QPointF &, const QGlyphRun &)>(
	    dlsym(RTLD_NEXT, "_ZN8QPainter12drawGlyphRunERK7QPointFRK9QGlyphRun"));
	if (qt) qt(this, position, run);
}
