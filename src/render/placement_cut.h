// src/render/placement_cut.h -- what is over a picture, cut out of it.
//
// INTERNAL. Two callers: the compositor, for a window above another, and the
// paint device, for what one window drew over its own picture.
#pragma once
#include "qtty/cell.h"

namespace Qtty {

// The pictures from `from` up to, not including, `to` are no longer shown
// inside `hole`. Those after them move along where one becomes several.
void cut_placements(QVector<CellImage> &images, int from, int to, const QRect &hole);

} // namespace Qtty
