// qtty/qdrag_exec.h -- makes QDrag::exec() itself work on a terminal, and
// QDropEvent::source() answer during it.
//
// Include it in ONE source file of the program, the one with main() say, and
// nowhere else:
//
//     #include <qtty/qdrag_exec.h>
//
// Every drag then goes through Qtty::exec_drag() while a terminal is driven:
// the program's own, written as `drag->exec(...)`, and the ones Qt's item
// views start by themselves, which no program can spell differently -- a list
// in InternalMove, a table with setDragEnabled(). In a GUI run the call goes
// to Qt as it always did.
//
// IT DEFINES FUNCTIONS OF QT'S, which is why it is a header to choose and not
// part of the library: qtty adds nothing outside its namespace to a program
// that did not ask. The dynamic linker takes a program's own definition of a
// function before a library's, for the library's callers too. So it has no
// effect, and does no harm, where Qt is linked statically or the program is
// itself loaded as a library, as on Android: use exec_drag() there.
#pragma once
#include <QDrag>
#include <QDropEvent>
#include <dlfcn.h>
#include "qtty/application.h"
#include "qtty/drag.h"

Qt::DropAction QDrag::exec(Qt::DropActions supported, Qt::DropAction preferred) {
	if (Qtty::is_tui_active()) return Qtty::exec_drag(this, supported, preferred);
	// Qt's own, found behind this one. A member function is called as a
	// plain one with the object first, in the ABI that names it like this.
	using Exec = Qt::DropAction (*)(QDrag *, Qt::DropActions, Qt::DropAction);
	static const Exec qt = reinterpret_cast<Exec>(
	    dlsym(RTLD_NEXT, "_ZN5QDrag4execE6QFlagsIN2Qt10DropActionEES2_"));
	return qt ? qt(this, supported, preferred) : Qt::IgnoreAction;
}

Qt::DropAction QDrag::exec(Qt::DropActions supported) {
	return exec(supported, Qt::IgnoreAction);
}

// Whose drag it is, which is how a view knows a move inside itself and most
// drop handlers a move from a copy.
QObject *QDropEvent::source() const {
	// Not drag_active(), which a drag is no more while its drop is handled.
	if (QObject *const from = Qtty::drag_source()) return from;
	using Source = QObject *(*)(const QDropEvent *);
	static const Source qt = reinterpret_cast<Source>(
	    dlsym(RTLD_NEXT, "_ZNK10QDropEvent6sourceEv"));
	return qt ? qt(this) : nullptr;
}
