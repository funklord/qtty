// src/runtime/input_state.h -- what the terminal says is held down.
//
// INTERNAL. Qt fills QGuiApplication::mouseButtons() and keyboardModifiers()
// from a platform's events and from no others, so the router keeps its own;
// see held_buttons() in qtty/application.h.
#pragma once
#include "qtty/backend.h"

class QWidget;

namespace Qtty {

// Qt's own answers, also in a program that defines the calls itself
// (qtty/qapplication_state.h), whose are the library's.
QWidget *qt_active_window();
QWidget *qt_focus_widget();

// Qt has sent the focus events itself, as it does for a window it holds to be
// active; set_focus_widget() is not to send them again.
void note_focus_told(QWidget *now);

void note_input(const MouseEvent &m);
void note_input(const KeyEvent &k);
void forget_input();                 // the terminal is somebody else's

} // namespace Qtty
