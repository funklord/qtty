// qtty/qapplication_state.h -- makes Qt's own questions about the moment
// answer on a terminal: who has the focus, which window is active, what is
// under a point, and which buttons and modifiers are held.
//
//     QWidget::hasFocus()             QApplication::focusWidget()
//     QWidget::isActiveWindow()       QApplication::activeWindow()
//     QApplication::widgetAt()        QApplication::topLevelAt()
//     QGuiApplication::mouseButtons()
//     QGuiApplication::keyboardModifiers()
//
// and makes QWidget::activateWindow() bring a window to the front, which is what it
// does where one window is shown at a time.
//
// Qt answers them from what a platform told it, and no platform is there:
// `no`, null and nothing held, for the length of the run. An Edit menu that
// sends Copy to QApplication::focusWidget() copied nothing.
//
// Include it in ONE source file of the program and nowhere else, as
// qtty/qdrag_exec.h is and for its reasons, which that file gives: it DEFINES
// FUNCTIONS OF QT'S, and has no effect where Qt is linked statically or the
// program is itself loaded as a library. Qtty::keyboard_focus(),
// active_window(), widget_at(), held_buttons() and held_modifiers() are the
// calls to make there. In a GUI run all are Qt's own.
//
// Qt's OWN CALLS of the first six keep Qt's own answer, which its widgets are
// made to agree with: told that a window is active, QWidget::setFocus() sends
// the focus events that the router has already sent. Who called is read from the
// return address, so an event handler that ENDS in `return hasFocus();` may be
// answered as Qt is; keep the answer in a variable, or ask Qtty's.
#pragma once
#include <QApplication>
#include <QWidget>
#include <dlfcn.h>
#include <link.h>
#include "qtty/application.h"
#include "qtty/grid.h"

namespace Qtty {
namespace state_detail {

template <typename Function>
Function *qt(const char *name) {
	return reinterpret_cast<Function *>(dlsym(RTLD_NEXT, name));
}

// Where the Widgets library's code is, found once. Not dladdr() for each call:
// that reads a library's whole symbol table, and Qt asks hasFocus() of every
// widget it lays out.
struct Code {
	quintptr inside = 0, from = 0, to = 0;
};

inline int find_code(dl_phdr_info *object, size_t, void *into) {
	Code *const c = static_cast<Code *>(into);
	for (int i = 0; i < object->dlpi_phnum; ++i) {
		const auto &part = object->dlpi_phdr[i];
		const quintptr start = object->dlpi_addr + part.p_vaddr;
		if (part.p_type != PT_LOAD || c->inside < start
		    || c->inside - start >= part.p_memsz) continue;
		c->from = start;
		c->to = start + part.p_memsz;
		return 1;
	}
	return 0;
}

// Is the terminal's answer the one to give to who called from here?
inline bool ours(void *caller) {
	if (!is_tui_active()) return false;
	static const Code widgets = [] {
		Code c;
		c.inside = quintptr(dlsym(RTLD_NEXT, "_ZNK7QWidget8hasFocusEv"));
		if (c.inside) dl_iterate_phdr(find_code, &c);
		return c;
	}();
	const quintptr at = quintptr(caller);
	return at < widgets.from || at >= widgets.to;
}

} // namespace state_detail
} // namespace Qtty

// `noinline` on those that ask who called, or it would be the caller's caller.

__attribute__((noinline)) bool QWidget::hasFocus() const {
	using namespace Qtty::state_detail;
	if (ours(__builtin_return_address(0))) {
		const QWidget *const focus = Qtty::keyboard_focus();
		for (const QWidget *w = this; focus && w; w = w->focusProxy())
			if (w == focus) return true;
		return false;
	}
	static auto *const f = qt<bool(const QWidget *)>("_ZNK7QWidget8hasFocusEv");
	return f && f(this);
}

__attribute__((noinline)) bool QWidget::isActiveWindow() const {
	using namespace Qtty::state_detail;
	if (ours(__builtin_return_address(0)))
		return window() == Qtty::active_window()
		       || (isVisible() && window()->windowType() == Qt::Popup);
	static auto *const f = qt<bool(const QWidget *)>("_ZNK7QWidget14isActiveWindowEv");
	return f && f(this);
}

__attribute__((noinline)) QWidget *QApplication::focusWidget() {
	using namespace Qtty::state_detail;
	if (ours(__builtin_return_address(0)))
		return Qtty::keyboard_focus();
	static auto *const f = qt<QWidget *()>("_ZN12QApplication11focusWidgetEv");
	return f ? f() : nullptr;
}

__attribute__((noinline)) QWidget *QApplication::activeWindow() {
	using namespace Qtty::state_detail;
	if (ours(__builtin_return_address(0))) return Qtty::active_window();
	static auto *const f = qt<QWidget *()>("_ZN12QApplication12activeWindowEv");
	return f ? f() : nullptr;
}

__attribute__((noinline)) QWidget *QApplication::widgetAt(const QPoint &at) {
	using namespace Qtty::state_detail;
	if (ours(__builtin_return_address(0))) return Qtty::widget_at(at);
	static auto *const f = qt<QWidget *(const QPoint &)>(
	    "_ZN12QApplication8widgetAtERK6QPoint");
	return f ? f(at) : nullptr;
}

__attribute__((noinline)) QWidget *QApplication::topLevelAt(const QPoint &at) {
	using namespace Qtty::state_detail;
	if (ours(__builtin_return_address(0))) {
		QWidget *const w = Qtty::widget_at(at);
		return w ? w->window() : nullptr;
	}
	static auto *const f = qt<QWidget *(const QPoint &)>(
	    "_ZN12QApplication10topLevelAtERK6QPoint");
	return f ? f(at) : nullptr;
}

// Whoever calls: as the last statement of an event handler it is a jump, and
// comes as though from Qt.
void QWidget::activateWindow() {
	using namespace Qtty::state_detail;
	if (Qtty::is_tui_active() && window()->isVisible()) window()->raise();
	static auto *const f = qt<void(QWidget *)>("_ZN7QWidget14activateWindowEv");
	if (f) f(this);
}


Qt::MouseButtons QGuiApplication::mouseButtons() {
	if (Qtty::is_tui_active()) return Qtty::held_buttons();
	static auto *const f = Qtty::state_detail::qt<Qt::MouseButtons()>(
	    "_ZN15QGuiApplication12mouseButtonsEv");
	return f ? f() : Qt::MouseButtons();
}

Qt::KeyboardModifiers QGuiApplication::keyboardModifiers() {
	if (Qtty::is_tui_active()) return Qtty::held_modifiers();
	static auto *const f = Qtty::state_detail::qt<Qt::KeyboardModifiers()>(
	    "_ZN15QGuiApplication17keyboardModifiersEv");
	return f ? f() : Qt::KeyboardModifiers();
}
