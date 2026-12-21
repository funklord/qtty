// qtty/src/runtime/hover.h -- what the pointer rests on, for whoever draws it.
//
// The router knows it and the compositor draws it, the way root_paint.h and
// handover.h pass theirs. In the widget's own coordinates: a list's row, a
// tab, or the whole of a control.
#pragma once

#include <QPointer>
#include <QRect>
#include <QWidget>

namespace Qtty {

class CellBuffer;

struct HoverMark {
	QPointer<QWidget> widget;
	QRect rect;
	bool operator==(const HoverMark &o) const {
		return widget == o.widget && rect == o.rect;
	}
};

const HoverMark &hover_mark();

// What lights up with the pointer at `local` in `w`: nothing for a widget a
// click does nothing to, and nothing for a menu, which highlights its own.
HoverMark hover_mark_at(QWidget *w, const QPoint &local);

// Draws it, if it is in this window, on a frame that has the window in it.
void apply_hover(const QWidget &root, CellBuffer &buf, const QPoint &origin);

} // namespace Qtty
