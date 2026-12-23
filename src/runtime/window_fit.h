// src/runtime/window_fit.h -- what exec() tells the compositor of the windows
// it sizes to the terminal.
//
// INTERNAL. Not shipped in include/qtty/, because an application has nothing
// to say here: it sizes its windows as it does on a desktop.
#pragma once

#include <QSize>

class QWidget;

namespace Qtty {

// That exec() is running a window, or a dialog opened outside it. Not true of
// a program composing its own frames, whose windows are its own to size.
bool run_is_driven();

// The size a window had before exec() gave it the terminal's: how far down
// widgets that were placed by hand can be.
void window_asked(QWidget *w, const QSize &size);

} // namespace Qtty
