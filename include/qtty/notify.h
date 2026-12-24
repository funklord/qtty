// qtty/notify.h -- a desktop notification, shown where the person is
// (project.md 8.823).
//
// A program on a terminal has two desktops to tell: the one of the machine
// it runs on, over D-Bus, which is QSystemTrayIcon::showMessage() and what
// Qtty::SystemTrayIcon does; and the one its TERMINAL is on. Over ssh only
// the second has anybody in front of it. A terminal shows a notification it
// is handed in the stream: OSC 99 (kitty's protocol; kitty, foot and BeerSSH
// answer the query for it), or the older OSC 777 and OSC 9, which no
// terminal can be asked about and are sent only to the ones known to have
// them.
//
// SystemTrayIcon::show_message() uses this by itself, over ssh or where the
// machine has no notification service, so a program with a tray icon has
// nothing to change. This header is for one without.
//
// Every call is safe without such a terminal and does nothing there.
#pragma once
#include <QString>
#include <functional>

namespace Qtty {

struct Notification {
	QString title;
	QString body;
	// How long it stays, in milliseconds: negative leaves it to the desktop,
	// 0 until it is dismissed. OSC 99 only.
	int timeout_ms = -1;
	// A name of the program's own choosing: a later notification with the
	// same name replaces this one, as a progress report wants. Empty, each
	// stands by itself. OSC 99 only.
	QString replaces;
	// Called from the event loop when the person activates it, which also
	// brings the terminal's window forward. OSC 99 only, and not every
	// terminal reports it: no call is not a sign that nobody saw it.
	std::function<void()> clicked;
};

// Whether the terminal shows notifications: it answered the OSC 99 query, or
// names itself as one with OSC 777 or OSC 9. Ask once exec() has taken the
// terminal; before it nothing has answered and this is always false.
bool notifications_available();

// Sends `n` to the terminal. False where nothing was sent -- no terminal, one
// not known to show any, one handed to a child by shell_out(), an empty title
// and body. Control characters are dropped, a line break or a tab in the title
// becoming a space; the body keeps its lines where the terminal has OSC 99, and
// they too are parted by spaces elsewhere. Each text is cut at 2048 bytes of
// UTF-8, the most one OSC 99 sequence carries.
bool notify(const Notification &n);

} // namespace Qtty
