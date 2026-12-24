// qtty/qsystemtrayicon_show.h -- makes QSystemTrayIcon itself work on a
// terminal: the icon in the desktop's tray and its messages.
//
// Include it in ONE source file of the program, the one with main() say, and
// nowhere else, as qtty/qdrag_exec.h is and for its reasons, which that file
// gives: it DEFINES FUNCTIONS OF QT'S, and has no effect where Qt is linked
// statically or the program is itself loaded as a library. There the class to
// use is Qtty::SystemTrayIcon, which is what this calls.
//
// Only where Qt's platform is the offscreen one, which has no tray. Asked of
// the platform and not of is_tui_active(), a program showing its icon from its
// window's constructor, before exec(). In a GUI run every call is Qt's own.
//
// A click for the icon's menu opens it in the terminal: the desktop is given
// no copy of it to show.
#pragma once
#include <QGuiApplication>
#include <QMenu>
#include <QSystemTrayIcon>
#include <QVariant>
#include <dlfcn.h>
#include "qtty/tray.h"

namespace Qtty {
namespace qsystemtrayicon_show {

inline bool ours() {
	return QGuiApplication::platformName() == QLatin1String("offscreen");
}

// Qt's own, found behind these. A member function is called as a plain one
// with the object first, in the ABI that names it like this.
template <typename Function>
Function *qt(const char *name) {
	return reinterpret_cast<Function *>(dlsym(RTLD_NEXT, name));
}

// The icon the desktop is given, which goes with Qt's.
inline SystemTrayIcon *shown_for(const QSystemTrayIcon *icon) {
	return icon->findChild<SystemTrayIcon *>(QString(), Qt::FindDirectChildrenOnly);
}

inline void set_picture(SystemTrayIcon *shown, const QIcon &icon) {
	shown->set_icon_name(icon.name());
	shown->set_icon(icon);
}

inline SystemTrayIcon *made_for(QSystemTrayIcon *icon) {
	if (SystemTrayIcon *const had = shown_for(icon)) return had;
	auto *const shown = new SystemTrayIcon(icon);
	set_picture(shown, icon->icon());
	shown->set_tool_tip(icon->toolTip());
	QObject::connect(shown, &SystemTrayIcon::activated, icon,
	                 [icon](SystemTrayIcon::ActivationReason why) {
		if (why == SystemTrayIcon::Context && icon->contextMenu())
			icon->contextMenu()->popup(QPoint());
		Q_EMIT icon->activated(QSystemTrayIcon::ActivationReason(int(why)));
	});
	QObject::connect(shown, &SystemTrayIcon::message_clicked, icon,
	                 &QSystemTrayIcon::messageClicked);
	return shown;
}

inline const char *asked() { return "_qtty_tray_icon_asked_for"; }

// Of an icon that was asked for only, as Qt has it -- though a desktop with no
// tray to put it in may still have a place for its messages.
inline void say(QSystemTrayIcon *icon, const QString &title, const QString &body,
                const QString &name, int ms) {
	if (icon->isVisible()) made_for(icon)->show_message(title, body, name, ms);
}

} // namespace qsystemtrayicon_show
} // namespace Qtty

bool QSystemTrayIcon::isSystemTrayAvailable() {
	namespace q = Qtty::qsystemtrayicon_show;
	if (q::ours()) return Qtty::SystemTrayIcon::is_available();
	static auto *const own = q::qt<bool()>("_ZN15QSystemTrayIcon21isSystemTrayAvailableEv");
	return own && own();
}

bool QSystemTrayIcon::supportsMessages() {
	namespace q = Qtty::qsystemtrayicon_show;
	if (q::ours()) return Qtty::SystemTrayIcon::messages_available();
	static auto *const own = q::qt<bool()>("_ZN15QSystemTrayIcon16supportsMessagesEv");
	return own && own();
}

void QSystemTrayIcon::setVisible(bool visible) {
	namespace q = Qtty::qsystemtrayicon_show;
	if (q::ours()) {
		setProperty(q::asked(), visible);
		if (visible) q::made_for(this)->show();
		else if (Qtty::SystemTrayIcon *const shown = q::shown_for(this)) shown->hide();
		return;
	}
	static auto *const own = q::qt<void(QSystemTrayIcon *, bool)>(
	    "_ZN15QSystemTrayIcon10setVisibleEb");
	if (own) own(this, visible);
}

bool QSystemTrayIcon::isVisible() const {
	namespace q = Qtty::qsystemtrayicon_show;
	if (q::ours()) return property(q::asked()).toBool();
	static auto *const own = q::qt<bool(const QSystemTrayIcon *)>(
	    "_ZNK15QSystemTrayIcon9isVisibleEv");
	return own && own(this);
}

void QSystemTrayIcon::setIcon(const QIcon &icon) {
	namespace q = Qtty::qsystemtrayicon_show;
	static auto *const own = q::qt<void(QSystemTrayIcon *, const QIcon &)>(
	    "_ZN15QSystemTrayIcon7setIconERK5QIcon");
	if (own) own(this, icon);                  // which icon() answers from
	if (!q::ours()) return;
	if (Qtty::SystemTrayIcon *const shown = q::shown_for(this))
		q::set_picture(shown, icon);
}

void QSystemTrayIcon::setToolTip(const QString &tip) {
	namespace q = Qtty::qsystemtrayicon_show;
	static auto *const own = q::qt<void(QSystemTrayIcon *, const QString &)>(
	    "_ZN15QSystemTrayIcon10setToolTipERK7QString");
	if (own) own(this, tip);
	if (!q::ours()) return;
	if (Qtty::SystemTrayIcon *const shown = q::shown_for(this))
		shown->set_tool_tip(tip);
}

void QSystemTrayIcon::showMessage(const QString &title, const QString &body,
                                  const QIcon &icon, int ms) {
	namespace q = Qtty::qsystemtrayicon_show;
	if (q::ours()) { q::say(this, title, body, icon.name(), ms); return; }
	static auto *const own = q::qt<void(QSystemTrayIcon *, const QString &,
	                                    const QString &, const QIcon &, int)>(
	    "_ZN15QSystemTrayIcon11showMessageERK7QStringS2_RK5QIconi");
	if (own) own(this, title, body, icon, ms);
}

void QSystemTrayIcon::showMessage(const QString &title, const QString &body,
                                  MessageIcon icon, int ms) {
	namespace q = Qtty::qsystemtrayicon_show;
	if (q::ours()) {
		q::say(this, title, body,
		       QLatin1String(icon == Critical ? "dialog-error"
		                     : icon == Warning ? "dialog-warning"
		                     : icon == Information ? "dialog-information" : ""), ms);
		return;
	}
	static auto *const own = q::qt<void(QSystemTrayIcon *, const QString &,
	                                    const QString &, MessageIcon, int)>(
	    "_ZN15QSystemTrayIcon11showMessageERK7QStringS2_NS_11MessageIconEi");
	if (own) own(this, title, body, icon, ms);
}
