// qtty/qscreen_geometry.h -- makes QScreen say how large the terminal is.
//
//     QScreen::geometry()         QScreen::size()
//     QScreen::availableGeometry(), virtualGeometry() and the others of size
//     QDesktopWidget::screenGeometry() and availableGeometry(), in Qt 5
//
// A program sizes what it opens by its screen: a dialog at half of it, a preview
// at an eighth. The screen Qt has here is one of 10000 by 10000 pixels, or Qt
// would move and fold menus that fit the terminal, and Qt Designer's preview of
// a form was 1344 pixels square, with the dialog's buttons far below the
// terminal's last row.
//
// Include it in ONE source file of the program and nowhere else, as
// qtty/qdrag_exec.h is and for its reasons, which that file gives: it DEFINES
// FUNCTIONS OF QT'S, and has no effect where Qt is linked statically or the
// program is itself loaded as a library. Qtty::terminal_area() is the call to
// make there. In a GUI run all are Qt's own.
//
// Qt's OWN CALLS keep Qt's own answer, for the menus' sake. Who called is read
// from the return address, so keep the answer in a variable: a function that ENDS
// in `return screen->size();` is answered as whoever called it is.
#pragma once
#include <QtGlobal>
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
#include <QDesktopWidget>
#endif
#include <QScreen>
#include <QWidget>
#include "qtty/application.h"
#include "qtty/qt_caller.h"

namespace Qtty {
namespace state_detail {

// The terminal, for a caller that is the program; nothing for Qt.
inline QRect screen_for(const void *caller) {
	static const Code gui = code_of("_ZNK7QScreen8geometryEv");
	static const Code widgets = code_of("_ZNK7QWidget8hasFocusEv");
	return gui.has(caller) || widgets.has(caller) ? QRect() : terminal_area();
}

} // namespace state_detail
} // namespace Qtty

// `noinline`, or it would be the caller's caller.

__attribute__((noinline)) QRect QScreen::geometry() const {
	using namespace Qtty::state_detail;
	const QRect area = screen_for(__builtin_return_address(0));
	if (!area.isEmpty()) return area;
	static auto *const f = qt<QRect(const QScreen *)>("_ZNK7QScreen8geometryEv");
	return f ? f(this) : QRect();
}

__attribute__((noinline)) QRect QScreen::availableGeometry() const {
	using namespace Qtty::state_detail;
	const QRect area = screen_for(__builtin_return_address(0));
	if (!area.isEmpty()) return area;
	static auto *const f = qt<QRect(const QScreen *)>("_ZNK7QScreen17availableGeometryEv");
	return f ? f(this) : QRect();
}

__attribute__((noinline)) QRect QScreen::virtualGeometry() const {
	using namespace Qtty::state_detail;
	const QRect area = screen_for(__builtin_return_address(0));
	if (!area.isEmpty()) return area;
	static auto *const f = qt<QRect(const QScreen *)>("_ZNK7QScreen15virtualGeometryEv");
	return f ? f(this) : QRect();
}

__attribute__((noinline)) QRect QScreen::availableVirtualGeometry() const {
	using namespace Qtty::state_detail;
	const QRect area = screen_for(__builtin_return_address(0));
	if (!area.isEmpty()) return area;
	static auto *const f = qt<QRect(const QScreen *)>("_ZNK7QScreen24availableVirtualGeometryEv");
	return f ? f(this) : QRect();
}

__attribute__((noinline)) QSize QScreen::size() const {
	using namespace Qtty::state_detail;
	const QRect area = screen_for(__builtin_return_address(0));
	if (!area.isEmpty()) return area.size();
	static auto *const f = qt<QSize(const QScreen *)>("_ZNK7QScreen4sizeEv");
	return f ? f(this) : QSize();
}

__attribute__((noinline)) QSize QScreen::availableSize() const {
	using namespace Qtty::state_detail;
	const QRect area = screen_for(__builtin_return_address(0));
	if (!area.isEmpty()) return area.size();
	static auto *const f = qt<QSize(const QScreen *)>("_ZNK7QScreen13availableSizeEv");
	return f ? f(this) : QSize();
}

__attribute__((noinline)) QSize QScreen::virtualSize() const {
	using namespace Qtty::state_detail;
	const QRect area = screen_for(__builtin_return_address(0));
	if (!area.isEmpty()) return area.size();
	static auto *const f = qt<QSize(const QScreen *)>("_ZNK7QScreen11virtualSizeEv");
	return f ? f(this) : QSize();
}

__attribute__((noinline)) QSize QScreen::availableVirtualSize() const {
	using namespace Qtty::state_detail;
	const QRect area = screen_for(__builtin_return_address(0));
	if (!area.isEmpty()) return area.size();
	static auto *const f = qt<QSize(const QScreen *)>("_ZNK7QScreen20availableVirtualSizeEv");
	return f ? f(this) : QSize();
}

// Qt 5's older way to ask.
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
__attribute__((noinline)) const QRect QDesktopWidget::screenGeometry(int of) const {
	using namespace Qtty::state_detail;
	const QRect area = screen_for(__builtin_return_address(0));
	if (!area.isEmpty()) return area;
	static auto *const f = qt<QRect(const QDesktopWidget *, int)>(
	    "_ZNK14QDesktopWidget14screenGeometryEi");
	return f ? f(this, of) : QRect();
}

__attribute__((noinline)) const QRect QDesktopWidget::screenGeometry(const QWidget *of) const {
	using namespace Qtty::state_detail;
	const QRect area = screen_for(__builtin_return_address(0));
	if (!area.isEmpty()) return area;
	static auto *const f = qt<QRect(const QDesktopWidget *, const QWidget *)>(
	    "_ZNK14QDesktopWidget14screenGeometryEPK7QWidget");
	return f ? f(this, of) : QRect();
}

__attribute__((noinline)) const QRect QDesktopWidget::availableGeometry(int of) const {
	using namespace Qtty::state_detail;
	const QRect area = screen_for(__builtin_return_address(0));
	if (!area.isEmpty()) return area;
	static auto *const f = qt<QRect(const QDesktopWidget *, int)>(
	    "_ZNK14QDesktopWidget17availableGeometryEi");
	return f ? f(this, of) : QRect();
}

__attribute__((noinline)) const QRect QDesktopWidget::availableGeometry(const QWidget *of) const {
	using namespace Qtty::state_detail;
	const QRect area = screen_for(__builtin_return_address(0));
	if (!area.isEmpty()) return area;
	static auto *const f = qt<QRect(const QDesktopWidget *, const QWidget *)>(
	    "_ZNK14QDesktopWidget17availableGeometryEPK7QWidget");
	return f ? f(this, of) : QRect();
}

#endif
