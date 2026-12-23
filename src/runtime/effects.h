// qtty/src/runtime/effects.h -- the graphics effects that say nothing in cells.
//
// Qt draws a widget that has a QGraphicsEffect into a picture and hands that
// to the effect. In cells the picture is of tiny words: a card with a drop
// shadow, and everything in it, came out as half-blocks nobody could read.
// The shadow, the tint and the strength are nothing a cell has, so those
// three effects are turned off and the widget draws itself.
//
// Not a strength of nought, which hides the widget. Not a blur, whose content
// is meant to be unreadable, and not an effect of the program's own, of which
// that is not known.
#pragma once

#include <QPointer>
#include <QVector>

class QGraphicsEffect;
class QWidget;

namespace Qtty {

using EffectsOff = QVector<QPointer<QGraphicsEffect>>;

// Turns off the ones in `window` that are on, and records them in `off`. An
// opacity that has come to nought since is turned on again. Changes nothing
// where nothing changed, as every change asks for another frame.
void quiet_effects(QWidget *window, EffectsOff &off);
void restore_effects(EffectsOff &off);

} // namespace Qtty
