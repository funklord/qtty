// qtty/qapplication_beep.h -- makes QApplication::beep() and alert() ring the
// terminal.
//
// Include it in ONE source file of the program and nowhere else, as
// qtty/qdrag_exec.h is and for its reasons, which that file gives: it DEFINES
// FUNCTIONS OF QT'S, and has no effect where Qt is linked statically or the
// program is itself loaded as a library. Qtty::bell() is the call to make
// there.
//
// alert() rings only while the terminal is not the one being typed into, as
// Qt marks no window that is active. In a GUI run both are Qt's own.
#pragma once
#include <QApplication>
#include <dlfcn.h>
#include "qtty/application.h"

void QApplication::beep() {
	if (Qtty::is_tui_active()) { Qtty::bell(); return; }
	static auto *const qt = reinterpret_cast<void (*)()>(
	    dlsym(RTLD_NEXT, "_ZN12QApplication4beepEv"));
	if (qt) qt();
}

void QApplication::alert(QWidget *widget, int duration) {
	if (Qtty::is_tui_active()) {
		if (!Qtty::terminal_focused()) Qtty::bell();
		return;
	}
	static auto *const qt = reinterpret_cast<void (*)(QWidget *, int)>(
	    dlsym(RTLD_NEXT, "_ZN12QApplication5alertEP7QWidgeti"));
	if (qt) qt(widget, duration);
}
