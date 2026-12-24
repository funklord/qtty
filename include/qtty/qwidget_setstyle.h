// qtty/qwidget_setstyle.h -- makes QWidget::setStyle() keep the terminal's
// drawing under a style given to one widget.
//
// `bar->setStyle(new QProxyStyle)` changes one thing about one widget and
// leaves the rest to the style below, which is the desktop's where the program
// named none. The library repairs that by itself as such a widget is polished.
// Under a style sheet it has to take the sheet off and lay it on again to reach
// the style, everything the sheet covers with it, and Mixxx, whose skin does
// this for hundreds of widgets under one sheet, stood black for minutes.
//
// Include it in ONE source file of the program and nowhere else, as
// qtty/qdrag_exec.h is and for its reasons, which that file gives: it DEFINES A
// FUNCTION OF QT'S, and has no effect where Qt is linked statically or the
// program is itself loaded as a library. Qtty::widget_style() is the call to
// make there. In a GUI run it is Qt's own.
#pragma once
#include <QWidget>
#include <dlfcn.h>
#include "qtty/application.h"

void QWidget::setStyle(QStyle *style) {
	static auto *const qt_set_style =
	    reinterpret_cast<void (*)(QWidget *, QStyle *)>(
	        dlsym(RTLD_NEXT, "_ZN7QWidget8setStyleEP6QStyle"));
	if (qt_set_style) qt_set_style(this, Qtty::widget_style(style));
}
